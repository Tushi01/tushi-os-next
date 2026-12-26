/* Linux IPC + socket objects: see ipc_sock.h. Single-CPU model
 * like the rest of the kernel: object state is mutated under cli
 * sections, blocking loops sleep one tick and re-check (the same
 * pattern as pipes/futexes), deliverable signals interrupt with
 * EINTR. No object is freed while a caller holds a pin: fd refs
 * and peer-link refs are counted separately, teardown runs when
 * the last fd ref goes away. */
#include <stddef.h>
#include "ipc_sock.h"
#include "ipc_addr.h"
#include "compat.h"
#include "kernel.h"
#include "hal.h"
#include "pit.h"
#include "net.h"
#include "vfs.h"
#include "tushifs.h"
#include "tushi/syscall.h"

#define POLLIN_ 1
#define POLLPRI_ 2
#define POLLOUT_ 4
#define POLLERR_ 8
#define POLLHUP_ 16
#define POLLNVAL_ 32
#define EPOLLRDHUP_ 0x2000u
#define EPOLLET_ (1u << 31)
#define EPOLLONESHOT_ (1u << 30)

#define MSG_OOB_ 1
#define MSG_PEEK_ 2
#define MSG_DONTWAIT_ 0x40
#define MSG_WAITALL_ 0x100
#define MSG_TRUNC_ 0x20
#define MSG_NOSIGNAL_ 0x4000
#define MSG_SUPPORTED_ (MSG_PEEK_ | MSG_DONTWAIT_ | MSG_WAITALL_ | \
                        MSG_TRUNC_ | MSG_NOSIGNAL_)

#define AF_UNIX_ 1
#define AF_INET_ 2
#define SOCK_STREAM_ 1
#define SOCK_DGRAM_ 2

#define STREAM_CAP 4096
#define DGRAM_MAX 1024
#define DGRAM_SLOTS 4
#define ACCEPT_MAX 16
#define EPOLL_ENTRIES 32
#define PATH_KEY_MAX IPC_PATH_KEY_MAX

enum ipc_kind {
    KIND_NONE = 0,
    KIND_EVENTFD,
    KIND_TIMERFD,
    KIND_SIGNALFD,
    KIND_EPOLL,
    KIND_SOCKET
};

typedef struct {
    uint16_t len;
    uint8_t family; /* AF_UNIX_/AF_INET_ of the sender */
    uint16_t port;  /* inet sender port, host order */
    uint32_t ip;    /* inet sender ip, host order */
    char path[PATH_KEY_MAX]; /* unix sender key, "" = unnamed */
    uint8_t data[DGRAM_MAX];
} dgram_t;

typedef struct {
    int target_fd;
    int target_encoded;
    uint32_t target_gen;
    uint32_t events;
    uint64_t data;
    int last_ready; /* edge-trigger state */
    uint32_t last_gen;
    int armed;      /* EPOLLONESHOT */
    int used;
} epoll_entry_t;

typedef struct ipc_obj {
    int used;
    int kind;
    int refs;      /* fd slots + pins */
    int link_refs; /* peer / accept-queue references */
    uint32_t gen;
    uint32_t data_gen; /* bumped when new readable data lands */
    /* eventfd */
    uint64_t counter;
    int semaphore;
    /* timerfd */
    int clockid;
    uint64_t deadline_tick; /* 0 = disarmed */
    uint64_t interval_ticks;
    uint64_t expirations;
    /* signalfd */
    uint64_t sigmask;
    int owner_tgid;
    void *owner_proc;
    /* epoll */
    epoll_entry_t entries[EPOLL_ENTRIES];
    /* socket */
    int domain, type; /* SOCK_STREAM_/SOCK_DGRAM_ */
    int bound;
    char bind_key[PATH_KEY_MAX]; /* unix: canonical abs path */
    int bind_abstract;
    uint64_t bind_inode; /* socket-file identity at bind (unix
                            pathname): connect/sendto must find
                            the same inode+generation, so an
                            unlinked+replaced file cannot inherit
                            the listener (audit swarm2 G) */
    uint32_t bind_gen;
    uint32_t bind_ip;   /* inet, host order */
    uint16_t bind_port; /* inet, host order */
    int listening;
    int backlog;
    int accept_queue[ACCEPT_MAX]; /* object indices */
    int accept_head, accept_len;
    int peer;        /* object index or -1 */
    uint32_t peer_gen;
    int connected;
    int peer_eof;    /* peer closed/shutdown WR: EOF after drain */
    int rd_shutdown;
    int wr_shutdown;
    int conn_error;  /* SO_ERROR pending */
    int reuseaddr, keepalive, nodelay;
    int rcvbuf, sndbuf;
    /* M17 external AF_INET: net_handle is a kernel/net.c
     * persistent endpoint (0 = none/local). ext_kind: 1 TCP,
     * 2 UDP. connect_pending: nonblocking connect in flight. */
    int net_handle, ext_kind, connect_pending;
    int broadcast, priority, rcvlowat, sndlowat;
    int linger_on, linger_sec;
    int ttl, tos;         /* IP_TTL/IP_TOS, applied on the wire */
    int keepidle, keepintvl, keepcnt; /* stored; no probes sent
                                       * (declared, docs) */
    uint64_t rcv_timeout_ticks, snd_timeout_ticks; /* 0 = forever */
    uint32_t peer_ip;   /* inet connected peer (dgram filter) */
    uint16_t peer_port;
    char peer_key[PATH_KEY_MAX]; /* unix connected peer key */
    /* stream receive ring */
    uint8_t sbuf[STREAM_CAP];
    uint32_t shead, slen;
    /* datagram receive queue */
    dgram_t dgrams[DGRAM_SLOTS];
    int dgram_head, dgram_len;
} ipc_obj_t;

static ipc_obj_t g_objs[FD_IPC_MAX];
static uint32_t g_next_gen = 1;
static uint16_t g_ephemeral = 49152;
/* Serialises unix bind/connect path registry + VFS file creation
 * so two threads cannot both claim one path. Never held while
 * blocking on data. */
static mutex_t g_bind_mutex;

static void timerfd_update(ipc_obj_t *o);
static ipc_obj_t *obj_of(int encoded)
{
    if (!FD_IS_IPC(encoded))
        return NULL;
    ipc_obj_t *o = &g_objs[FD_IPC_IDX(encoded)];
    return o->used ? o : NULL;
}

static ipc_obj_t *peer_of(ipc_obj_t *o)
{
    if (o->peer < 0 || o->peer >= FD_IPC_MAX)
        return NULL;
    ipc_obj_t *p = &g_objs[o->peer];
    if (!p->used || p->gen != o->peer_gen)
        return NULL;
    return p;
}

/* Allocate a zeroed object with refs=1 (for the fd slot being
 * installed). Caller holds cli or accepts the race-free single
 * CPU check-then-set under cli here. */
static ipc_obj_t *obj_alloc(int kind)
{
    uint64_t fl = hal_read_rflags();
    hal_cli();
    ipc_obj_t *o = NULL;
    for (int i = 0; i < FD_IPC_MAX; i++)
        if (!g_objs[i].used) {
            o = &g_objs[i];
            break;
        }
    if (o) {
        uint32_t gen = g_next_gen++;
        if (!g_next_gen)
            g_next_gen = 1;
        memset(o, 0, sizeof(*o));
        o->used = 1;
        o->kind = kind;
        o->refs = 1;
        o->gen = gen;
        o->peer = -1;
        o->rcvbuf = STREAM_CAP;
        o->sndbuf = STREAM_CAP;
        o->ttl = 64;
        o->keepidle = 7200;
        o->keepintvl = 75;
        o->keepcnt = 9;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return o;
}

static int obj_index(ipc_obj_t *o) { return (int)(o - g_objs); }

/* Install o (refs already counts this slot) into t's fd table.
 * On failure the caller drops the reference. */
static int64_t obj_install(task_t *t, ipc_obj_t *o, int fd_flags)
{
    fd_lock(t);
    int limit = process_fd_limit(t);
    int slot = -1;
    for (int i = 0; i < limit; i++)
        if (t->fds[i] == FD_CLOSED) {
            slot = i;
            break;
        }
    if (slot >= 0) {
        t->fds[slot] = FD_IPC_ENCODE(obj_index(o));
        t->fd_flags[slot] = fd_flags;
    }
    fd_unlock(t);
    return slot >= 0 ? slot : -LX_EMFILE;
}

static int64_t create_and_install(task_t *t, int kind, int fd_flags,
                                  ipc_obj_t **out)
{
    ipc_obj_t *o = obj_alloc(kind);
    if (!o)
        return -LX_ENOMEM;
    int64_t fd = obj_install(t, o, fd_flags);
    if (fd < 0) {
        ipc_unref(FD_IPC_ENCODE(obj_index(o)));
        return fd;
    }
    if (out)
        *out = o;
    return fd;
}

void ipc_ref(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    o->refs++;
    if (fl & (1ULL << 9))
        hal_sti();
}

/* Teardown when the last fd reference goes away: notify the peer
 * (EOF), drop the peer link, release queued accept objects.
 * Caller holds cli. May recursively drop link refs. */
static void obj_teardown_locked(ipc_obj_t *o)
{
    if (o->kind != KIND_SOCKET)
        return;
    o->listening = 0;
    if (o->net_handle) {
        /* External endpoint: FIN (or RST when SO_LINGER is 0)
         * goes out now; the net.c slot frees itself when the
         * close completes. Bounded TX spins only, safe here. */
        if (o->ext_kind == 1)
            net_tcp_close(o->net_handle,
                          o->linger_on && o->linger_sec == 0);
        else if (o->ext_kind == 2)
            net_udp_close(o->net_handle);
        o->net_handle = 0;
        o->ext_kind = 0;
        o->connect_pending = 0;
    }
    while (o->accept_len > 0) {
        int idx = o->accept_queue[o->accept_head];
        o->accept_head = (o->accept_head + 1) % ACCEPT_MAX;
        o->accept_len--;
        ipc_obj_t *child = &g_objs[idx];
        if (child->used && child->link_refs > 0) {
            /* The queued connection is aborted: its client sees
             * EOF/reset, like a listener closing with a pending
             * connection. */
            ipc_obj_t *client = peer_of(child);
            if (client) {
                client->peer_eof = 1;
                client->conn_error = LX_ECONNRESET;
            }
            child->link_refs--;
            if (child->refs <= 0 && child->link_refs <= 0) {
                obj_teardown_locked(child);
                child->used = 0;
                child->kind = KIND_NONE;
            }
        }
    }
    ipc_obj_t *p = peer_of(o);
    if (p) {
        p->peer_eof = 1;
        p->data_gen++;
        if (p->peer == obj_index(o)) {
            p->peer = -1;
            if (o->link_refs > 0)
                o->link_refs--;
        }
        o->peer = -1;
        if (p->link_refs > 0)
            p->link_refs--;
        if (p->refs <= 0 && p->link_refs <= 0) {
            obj_teardown_locked(p);
            p->used = 0;
            p->kind = KIND_NONE;
        }
    }
    o->connected = 0;
    o->bound = 0;
}

void ipc_unref(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (o->refs > 0)
        o->refs--;
    if (o->refs <= 0) {
        obj_teardown_locked(o);
        if (o->link_refs <= 0) {
            o->used = 0;
            o->kind = KIND_NONE;
        }
    }
    if (fl & (1ULL << 9))
        hal_sti();
}

int ipc_is_socket(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    return o && o->kind == KIND_SOCKET;
}

uint32_t ipc_generation(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    return o ? o->gen : 0;
}

uint32_t ipc_data_gen(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return 0;
    if (o->kind == KIND_SIGNALFD) {
        /* Pending bits are the edge source. */
        uint32_t h = 0;
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *cand = task_by_index(i);
            if (cand && cand->is_user &&
                cand->tgid == o->owner_tgid &&
                cand->proc == o->owner_proc)
                h ^= (uint32_t)(cand->pending_signals &
                                o->sigmask);
        }
        return h;
    }
    if (o->kind == KIND_TIMERFD)
        timerfd_update(o);
    if (o->kind == KIND_SOCKET && o->net_handle) {
        /* Edge source for external sockets: state + queue depth
         * change as frames land during net_service(). */
        net_service();
        uint32_t h = o->data_gen;
        if (o->ext_kind == 2)
            h ^= (uint32_t)net_udp_readable(o->net_handle) * 2654435761u;
        else
            h ^= (uint32_t)net_tcp_state(o->net_handle) * 40503u;
        return h;
    }
    return o->data_gen;
}

/* ---- M17 external networking helpers ---- */

/* DHCP lease hook (kernel/net.c): rewrite /etc/resolv.conf with
 * the lease's DNS server so musl getaddrinfo resolves through
 * real UDP. Kernel context, root-owned file; failures are
 * silent (no disk mounted yet at early DHCP is possible, the
 * seeded default nameserver then stays). */
void net_lease_hook(uint32_t dns_ip)
{
    if (!dns_ip)
        return;
    tushifs_t *fs = vfs_root_fs();
    if (!fs)
        return;
    char buf[96];
    const char *pre = "# Tushi OS NEXT: DHCP lease\nnameserver ";
    int n = 0;
    while (pre[n] && n < (int)sizeof(buf) - 24) {
        buf[n] = pre[n];
        n++;
    }
    for (int part = 3; part >= 0; part--) {
        uint32_t v = (dns_ip >> (part * 8)) & 0xFFu;
        char tmp[4];
        int ti = 0;
        if (v == 0)
            tmp[ti++] = '0';
        while (v) {
            tmp[ti++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (ti)
            buf[n++] = tmp[--ti];
        if (part)
            buf[n++] = '.';
    }
    buf[n++] = '\n';
    vfs_lock();
    if (tushifs_stat(fs, "/etc/resolv.conf",
                     &(tushifs_stat_t){ 0 }) != 0)
        (void)tushifs_create(fs, "/etc/resolv.conf", 0);
    uint64_t wrote = 0;
    (void)tushifs_truncate(fs, "/etc/resolv.conf", 0);
    (void)tushifs_write(fs, "/etc/resolv.conf", 0, buf,
                        (uint64_t)n, &wrote);
    vfs_unlock();
}

/* Map a negative NET_ERR_* to a negative Linux errno. */
static int64_t net_to_lx(int rc)
{
    switch (rc) {
    case NET_ERR_INVAL: return -LX_EINVAL;
    case NET_ERR_NODEV: return -LX_ENETUNREACH;
    case NET_ERR_TIMEOUT: return -LX_ETIMEDOUT;
    case NET_ERR_NOADDR: return -LX_ENETUNREACH;
    case NET_ERR_RESET: return -LX_ECONNRESET;
    case NET_ERR_REFUSED: return -LX_ECONNREFUSED;
    case NET_ERR_WOULD_BLOCK: return -LX_EAGAIN;
    case NET_ERR_PROTO: return -LX_ECONNRESET;
    default: return -LX_EIO;
    }
}

/* External traffic needs an address: bring the NIC up + DHCP on
 * first use (production init usually did already). */
static int64_t ensure_net(void)
{
    int rc = net_ensure();
    return rc == NET_OK ? 0 : net_to_lx(rc);
}

/* ---------------- constructors ---------------- */

int64_t ipc_eventfd_create(task_t *t, uint64_t initval, int semaphore,
                           int fd_flags)
{
    ipc_obj_t *o;
    int64_t fd = create_and_install(t, KIND_EVENTFD, fd_flags, &o);
    if (fd >= 0) {
        o->counter = initval;
        o->semaphore = semaphore;
    }
    return fd;
}

int64_t ipc_timerfd_create(task_t *t, int clockid, int fd_flags)
{
    if (clockid != 0 && clockid != 1 && clockid != 7)
        return -LX_EINVAL; /* REALTIME/MONOTONIC/BOOTTIME */
    ipc_obj_t *o;
    int64_t fd = create_and_install(t, KIND_TIMERFD, fd_flags, &o);
    if (fd >= 0)
        o->clockid = clockid;
    return fd;
}

int64_t ipc_signalfd_create(task_t *t, uint64_t mask, int fd_flags)
{
    ipc_obj_t *o;
    int64_t fd = create_and_install(t, KIND_SIGNALFD, fd_flags, &o);
    if (fd >= 0) {
        o->sigmask = mask;
        o->owner_tgid = t->tgid;
        o->owner_proc = t->proc;
    }
    return fd;
}

int64_t ipc_signalfd_setmask(int encoded, uint64_t mask)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SIGNALFD)
        return -LX_EINVAL;
    o->sigmask = mask;
    return 0;
}

int64_t ipc_epoll_create(task_t *t, int fd_flags)
{
    return create_and_install(t, KIND_EPOLL, fd_flags, NULL);
}

static uint64_t ns_to_ticks_ceil(uint64_t ns)
{
    /* PIT is 100 Hz: 10 ms grain, declared. */
    return (ns + 9999999ULL) / 10000000ULL;
}

int64_t ipc_timerfd_settime(int encoded, int abstime,
                            uint64_t value_ns, uint64_t interval_ns,
                            uint64_t realtime_now_ns,
                            uint64_t *old_value_ns,
                            uint64_t *old_interval_ns)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_TIMERFD)
        return -LX_EINVAL;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    uint64_t now = pit_ticks();
    if (old_value_ns)
        *old_value_ns = o->deadline_tick > now
                            ? (o->deadline_tick - now) * 10000000ULL
                            : 0;
    if (old_interval_ns)
        *old_interval_ns = o->interval_ticks * 10000000ULL;
    if (value_ns == 0) {
        o->deadline_tick = 0;
        o->interval_ticks = 0;
        o->expirations = 0;
    } else {
        uint64_t rel_ns;
        if (abstime) {
            uint64_t base_ns = o->clockid == 0
                                   ? realtime_now_ns
                                   : now * 10000000ULL;
            rel_ns = value_ns > base_ns ? value_ns - base_ns : 0;
        } else {
            rel_ns = value_ns;
        }
        uint64_t ticks = ns_to_ticks_ceil(rel_ns);
        if (ticks == 0)
            ticks = 1; /* past/zero-ish: fire next tick */
        o->deadline_tick = now + ticks;
        o->interval_ticks = interval_ns
                                ? ns_to_ticks_ceil(interval_ns)
                                : 0;
        if (interval_ns && o->interval_ticks == 0)
            o->interval_ticks = 1;
        o->expirations = 0;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return 0;
}

int64_t ipc_timerfd_gettime(int encoded, uint64_t realtime_now_ns,
                            uint64_t *value_ns, uint64_t *interval_ns)
{
    (void)realtime_now_ns;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_TIMERFD)
        return -LX_EINVAL;
    uint64_t now = pit_ticks();
    *value_ns = o->deadline_tick > now
                    ? (o->deadline_tick - now) * 10000000ULL
                    : 0;
    *interval_ns = o->interval_ticks * 10000000ULL;
    return 0;
}

/* Fold elapsed timer periods into expirations. Caller holds cli
 * or accepts single-CPU atomicity of the check. */
static void timerfd_update(ipc_obj_t *o)
{
    if (!o->deadline_tick)
        return;
    uint64_t now = pit_ticks();
    if (now < o->deadline_tick)
        return;
    if (o->interval_ticks) {
        uint64_t periods =
            (now - o->deadline_tick) / o->interval_ticks + 1;
        o->expirations += periods;
        o->data_gen++;
        o->deadline_tick += periods * o->interval_ticks;
    } else {
        o->expirations += 1;
        o->data_gen++;
        o->deadline_tick = 0;
    }
}

/* First pending signal in the signalfd mask across the owner's
 * thread group. consume=1 clears it. Returns signo or 0. */
static int signalfd_pick(ipc_obj_t *o, int consume)
{
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *cand = task_by_index(i);
        if (!cand || !cand->is_user || cand->tgid != o->owner_tgid ||
            cand->state == TASK_ZOMBIE || cand->state == TASK_REAPING ||
            cand->proc != o->owner_proc)
            continue;
        uint64_t pending = cand->pending_signals & o->sigmask;
        for (int sig = 1; sig <= 31; sig++)
            if (pending & (1ULL << (sig - 1))) {
                if (consume)
                    cand->pending_signals &= ~(1ULL << (sig - 1));
                return sig;
            }
    }
    return 0;
}

/* ---------------- poll ---------------- */

static int socket_poll_bits(ipc_obj_t *o)
{
    int r = 0;
    if (o->net_handle) {
        /* External endpoint: polling drives the stack (no RX
         * interrupt in this kernel, declared in net.h). */
        net_service();
        if (o->ext_kind == 2) {
            if (net_udp_readable(o->net_handle) > 0)
                r |= POLLIN_;
            r |= POLLOUT_;
            if (o->conn_error)
                r |= POLLERR_;
            return r;
        }
        int st = net_tcp_state(o->net_handle);
        if (st < 0)
            return POLLERR_ | POLLHUP_;
        if (st & (NET_TCP_F_RX_READY | NET_TCP_F_EOF))
            r |= POLLIN_;
        if (st & NET_TCP_F_EOF)
            r |= POLLHUP_;
        if (st & (NET_TCP_F_RESET | NET_TCP_F_REFUSED))
            r |= POLLERR_ | POLLHUP_;
        if (o->connect_pending &&
            (st & (NET_TCP_F_CONNECTED | NET_TCP_F_RESET |
                   NET_TCP_F_REFUSED))) {
            r |= POLLOUT_;
            if (st & NET_TCP_F_REFUSED)
                o->conn_error = LX_ECONNREFUSED;
            else if (st & NET_TCP_F_RESET)
                o->conn_error = LX_ETIMEDOUT;
        } else if (st & NET_TCP_F_TX_READY) {
            r |= POLLOUT_;
        }
        if (o->conn_error)
            r |= POLLERR_;
        return r;
    }
    if (o->listening) {
        if (o->accept_len > 0)
            r |= POLLIN_;
        return r;
    }
    if (o->type == SOCK_DGRAM_) {
        if (o->dgram_len > 0)
            r |= POLLIN_;
        r |= POLLOUT_;
        if (o->conn_error)
            r |= POLLERR_;
        return r;
    }
    /* stream */
    if (o->slen > 0 || o->peer_eof || o->rd_shutdown)
        r |= POLLIN_;
    if (o->peer_eof && o->slen == 0)
        r |= POLLHUP_;
    if (o->conn_error)
        r |= POLLERR_;
    ipc_obj_t *p = peer_of(o);
    if (o->connected && !o->wr_shutdown) {
        if (!p || o->peer_eof)
            r |= POLLERR_ | POLLHUP_;
        else if (p->slen < STREAM_CAP && !p->rd_shutdown)
            r |= POLLOUT_;
        else if (p->rd_shutdown)
            r |= POLLOUT_; /* writes are discarded, never block */
    }
    return r;
}

int ipc_poll(task_t *t, int encoded, int events)
{
    (void)t;
    (void)events;
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return POLLNVAL_;
    switch (o->kind) {
    case KIND_EVENTFD: {
        int r = 0;
        if (o->counter > 0)
            r |= POLLIN_;
        if (o->counter < UINT64_MAX - 1)
            r |= POLLOUT_;
        return r;
    }
    case KIND_TIMERFD:
        timerfd_update(o);
        return o->expirations > 0 ? POLLIN_ : 0;
    case KIND_SIGNALFD:
        return signalfd_pick(o, 0) ? POLLIN_ : 0;
    case KIND_EPOLL: {
        /* Ready when any watched fd is ready (nested epoll is
         * refused at ctl, so no recursion cycle exists). */
        for (int i = 0; i < EPOLL_ENTRIES; i++) {
            epoll_entry_t *e = &o->entries[i];
            if (!e->used || !e->armed)
                continue;
            task_t *cur = task_current();
            if (e->target_fd < 0 || e->target_fd >= TASK_FD_MAX ||
                cur->fds[e->target_fd] != e->target_encoded)
                continue;
            if (fd_poll(cur, e->target_fd, (int)e->events) &
                ((int)e->events | POLLERR_ | POLLHUP_))
                return POLLIN_;
        }
        return 0;
    }
    case KIND_SOCKET:
        return socket_poll_bits(o);
    default:
        return POLLNVAL_;
    }
}

int64_t ipc_readable(task_t *t, int encoded)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return -1;
    switch (o->kind) {
    case KIND_EVENTFD:
        return o->counter > 0 ? 8 : 0;
    case KIND_TIMERFD:
        timerfd_update(o);
        return o->expirations > 0 ? 8 : 0;
    case KIND_SIGNALFD:
        return signalfd_pick(o, 0) ? 128 : 0;
    case KIND_SOCKET:
        if (o->net_handle) {
            net_service();
            if (o->ext_kind == 2) {
                uint32_t full = 0;
                uint8_t one;
                int n = net_udp_recv(o->net_handle, &one, 1, 1,
                                     NULL, NULL, &full);
                return n >= 0 ? (int64_t)full : 0;
            }
            return (net_tcp_state(o->net_handle) &
                    NET_TCP_F_RX_READY)
                       ? 1
                       : 0;
        }
        if (o->type == SOCK_DGRAM_)
            return o->dgram_len > 0
                       ? o->dgrams[o->dgram_head].len
                       : 0;
        return o->slen;
    default:
        return -1;
    }
}

/* ---------------- read/write: event/timer/signal ---------------- */

static int64_t eventfd_read(task_t *t, ipc_obj_t *o, int fd_flags,
                            uint64_t user_buf, uint64_t len)
{
    if (len < 8)
        return -LX_EINVAL;
    if (!user_range_writable(user_buf, 8))
        return -LX_EFAULT;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (o->counter > 0) {
            uint64_t val = o->semaphore ? 1 : o->counter;
            o->counter -= val;
            if (fl & (1ULL << 9))
                hal_sti();
            if (copy_to_user(user_buf, &val, 8) != 0)
                return -LX_EFAULT;
            return 8;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

static int64_t eventfd_write(task_t *t, ipc_obj_t *o, int fd_flags,
                             uint64_t user_buf, uint64_t len)
{
    if (len < 8)
        return -LX_EINVAL;
    uint64_t val;
    if (copy_from_user(&val, user_buf, 8) != 0)
        return -LX_EFAULT;
    if (val == UINT64_MAX)
        return -LX_EINVAL;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (o->counter <= UINT64_MAX - 1 - val) {
            o->counter += val;
            o->data_gen++;
            if (fl & (1ULL << 9))
                hal_sti();
            return 8;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

static int64_t timerfd_read(task_t *t, ipc_obj_t *o, int fd_flags,
                            uint64_t user_buf, uint64_t len)
{
    if (len < 8)
        return -LX_EINVAL;
    if (!user_range_writable(user_buf, 8))
        return -LX_EFAULT;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        timerfd_update(o);
        if (o->expirations > 0) {
            uint64_t val = o->expirations;
            o->expirations = 0;
            if (fl & (1ULL << 9))
                hal_sti();
            if (copy_to_user(user_buf, &val, 8) != 0)
                return -LX_EFAULT;
            return 8;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

static int64_t signalfd_read(task_t *t, ipc_obj_t *o, int fd_flags,
                             uint64_t user_buf, uint64_t len)
{
    if (len < 128)
        return -LX_EINVAL;
    if (!user_range_writable(user_buf, 128))
        return -LX_EFAULT;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        int sig = signalfd_pick(o, 1);
        if (fl & (1ULL << 9))
            hal_sti();
        if (sig) {
            /* struct signalfd_siginfo (128 bytes). ssi_pid/uid
             * are 0: pending signals carry no sender record in
             * this kernel (declared). */
            uint8_t info[128];
            memset(info, 0, sizeof(info));
            uint32_t signo = (uint32_t)sig;
            memcpy(info, &signo, 4);
            if (copy_to_user(user_buf, info, sizeof(info)) != 0)
                return -LX_EFAULT;
            return 128;
        }
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

/* ---------------- socket address helpers ---------------- */

static void obj_local_addr(ipc_obj_t *o, ipc_sockaddr_t *a)
{
    memset(a, 0, sizeof(*a));
    a->family = o->domain;
    if (o->domain == AF_UNIX_) {
        if (o->bound) {
            ipc_key_copy(a->path, o->bind_key);
            a->abstract = o->bind_abstract;
        }
    } else {
        a->ip = o->bind_ip;
        a->port = o->bind_port;
    }
}

static void obj_peer_addr(ipc_obj_t *o, ipc_sockaddr_t *a)
{
    memset(a, 0, sizeof(*a));
    a->family = o->domain;
    ipc_obj_t *p = peer_of(o);
    if (o->domain == AF_UNIX_) {
        if (p && p->bound) {
            ipc_key_copy(a->path, p->bind_key);
            a->abstract = p->bind_abstract;
        } else if (o->peer_key[0]) {
            ipc_key_copy(a->path, o->peer_key);
            a->abstract = o->peer_port != 0; /* flag reuse, unix */
        }
    } else {
        a->ip = o->peer_ip;
        a->port = o->peer_port;
        if (p) {
            if (!a->ip)
                a->ip = p->bind_ip;
            if (!a->port)
                a->port = p->bind_port;
        }
    }
}

static int is_local_ip(uint32_t ip)
{
    if (ip == 0x7f000001u || ip == 0)
        return 1;
    const net_info_t *ni = net_info();
    return ni && ni->ip && ip == ni->ip;
}

/* Find a bound socket. unix: by key+abstract+type (type 0 = any).
 * inet: by port, ip compatible (0.0.0.0 wildcard), type. */
static ipc_obj_t *find_unix_bound(const char *key, int abstract,
                                  int type)
{
    for (int i = 0; i < FD_IPC_MAX; i++) {
        ipc_obj_t *o = &g_objs[i];
        if (o->used && o->kind == KIND_SOCKET &&
            o->domain == AF_UNIX_ && o->bound &&
            o->bind_abstract == abstract &&
            ipc_key_eq(o->bind_key, key) &&
            (type == 0 || o->type == type))
            return o;
    }
    return NULL;
}

static ipc_obj_t *find_inet_bound(uint32_t ip, uint16_t port, int type)
{
    for (int i = 0; i < FD_IPC_MAX; i++) {
        ipc_obj_t *o = &g_objs[i];
        if (o->used && o->kind == KIND_SOCKET &&
            o->domain == AF_INET_ && o->bound && o->type == type &&
            o->bind_port == port &&
            (o->bind_ip == 0 || o->bind_ip == ip || ip == 0))
            return o;
    }
    return NULL;
}

static uint16_t alloc_ephemeral(int type)
{
    for (int tries = 0; tries < 4096; tries++) {
        uint16_t port = g_ephemeral++;
        if (g_ephemeral < 49152)
            g_ephemeral = 49152;
        if (!find_inet_bound(0, port, type))
            return port;
    }
    return 0;
}

static int64_t tushi_to_lx(int64_t rc)
{
    if (rc >= 0)
        return rc;
    switch (-rc) {
    case TUSHI_EINVAL: return -LX_EINVAL;
    case TUSHI_EFAULT: return -LX_EFAULT;
    case TUSHI_ENOENT: return -LX_ENOENT;
    case TUSHI_EEXIST: return -LX_EEXIST;
    case TUSHI_EACCES: return -LX_EACCES;
    case TUSHI_ENOTDIR: return -LX_ENOTDIR;
    case TUSHI_EISDIR: return -LX_EISDIR;
    case TUSHI_ENOMEM: return -LX_ENOMEM;
    case TUSHI_EMFILE: return -LX_EMFILE;
    case TUSHI_EPERM: return -LX_EPERM;
    case TUSHI_EAGAIN: return -LX_EAGAIN;
    case TUSHI_EPIPE: return -LX_EPIPE;
    case TUSHI_EINTR: return -LX_EINTR;
    case TUSHI_ENOSPC: return -105; /* ENOSPC */
    case TUSHI_EROFS: return -30;   /* EROFS */
    default: return -LX_EIO;
    }
}


/* Resolve an AF_UNIX pathname address to its bound socket with
 * Linux pathname semantics: symlinks are followed (canonical
 * key), the file at the path must still be the exact inode+
 * generation created at bind (unlink+replace = ECONNREFUSED,
 * never a permission bypass through a fresh 0777 file), and the
 * caller needs write permission on that inode (stream connect
 * AND dgram sendto; audit swarm2 G: dgram had no check at all).
 * On success *out is pinned (ipc_ref) -- caller ipc_unref()s --
 * so the object cannot be torn down/reused while in use.
 * canon_out (PATH_KEY_MAX+20) receives the canonical path.
 * Caller holds g_bind_mutex. */
static int64_t unix_lookup(task_t *t, const ipc_sockaddr_t *a,
                           ipc_obj_t **out, char *canon_out)
{
    *out = NULL;
    if (a->abstract) {
        ipc_obj_t *target = find_unix_bound(a->path, 1, 0);
        if (!target)
            return -LX_ECONNREFUSED;
        ipc_key_copy(canon_out, a->path);
        ipc_ref(FD_IPC_ENCODE(obj_index(target)));
        *out = target;
        return 0;
    }
    char canon[128];
    int rc = vfs_resolve_path(t, a->path, canon, sizeof(canon), 1);
    if (rc != 0)
        return tushi_to_lx(rc);
    tushi_stat_t st;
    uint32_t gen = 0;
    rc = vfs_stat_identity_path(t, canon, &st, &gen);
    if (rc != 0)
        return tushi_to_lx(rc); /* missing path: ENOENT */
    if (st.is_dir)
        return -LX_ECONNREFUSED;
    ipc_obj_t *target = find_unix_bound(canon, 0, 0);
    if (!target)
        return -LX_ECONNREFUSED; /* stale/regular file */
    if (target->bind_inode != st.inode || target->bind_gen != gen)
        return -LX_ECONNREFUSED; /* replaced since bind */
    if (!vfs_perm_ok(t, &st, 2))
        return -LX_EACCES;
    ipc_key_copy(canon_out, canon);
    ipc_ref(FD_IPC_ENCODE(obj_index(target)));
    *out = target;
    return 0;
}

/* ---------------- socket create/bind/listen ---------------- */

static ipc_obj_t *socket_obj_new(int domain, int type)
{
    ipc_obj_t *o = obj_alloc(KIND_SOCKET);
    if (o) {
        o->domain = domain;
        o->type = type;
    }
    return o;
}

int64_t ipc_socket_create(task_t *t, int domain, int type,
                          int protocol, int fd_flags)
{
    if (domain != AF_UNIX_ && domain != AF_INET_)
        return -LX_EAFNOSUPPORT;
    if (type != SOCK_STREAM_ && type != SOCK_DGRAM_)
        return -LX_EPROTOTYPE;
    if (protocol != 0) {
        /* IPPROTO_TCP=6 for stream, IPPROTO_UDP=17 for dgram. */
        if (domain == AF_INET_ &&
            ((type == SOCK_STREAM_ && protocol == 6) ||
             (type == SOCK_DGRAM_ && protocol == 17)))
            ;
        else
            return -LX_EPROTONOSUPPORT;
    }
    ipc_obj_t *o = socket_obj_new(domain, type);
    if (!o)
        return -LX_ENOMEM;
    o->owner_tgid = t->tgid; /* creator snapshot (peer_owner) */
    o->owner_proc = t->proc;
    int64_t fd = obj_install(t, o, fd_flags);
    if (fd < 0)
        ipc_unref(FD_IPC_ENCODE(obj_index(o)));
    return fd;
}

static void pair_objects(ipc_obj_t *a, ipc_obj_t *b)
{
    uint64_t fl = hal_read_rflags();
    hal_cli();
    a->peer = obj_index(b);
    a->peer_gen = b->gen;
    b->peer = obj_index(a);
    b->peer_gen = a->gen;
    a->link_refs++;
    b->link_refs++;
    a->connected = 1;
    b->connected = 1;
    if (fl & (1ULL << 9))
        hal_sti();
}

int64_t ipc_socketpair(task_t *t, int domain, int type,
                       int protocol, int fd_flags, int fds_out[2])
{
    if (domain != AF_UNIX_)
        return -LX_EAFNOSUPPORT;
    if (type != SOCK_STREAM_ && type != SOCK_DGRAM_)
        return -LX_EPROTOTYPE;
    if (protocol != 0)
        return -LX_EPROTONOSUPPORT;
    ipc_obj_t *a = socket_obj_new(domain, type);
    ipc_obj_t *b = a ? socket_obj_new(domain, type) : NULL;
    if (!a || !b) {
        if (a)
            ipc_unref(FD_IPC_ENCODE(obj_index(a)));
        if (b)
            ipc_unref(FD_IPC_ENCODE(obj_index(b)));
        return -LX_ENOMEM;
    }
    a->owner_tgid = t->tgid;
    a->owner_proc = t->proc;
    b->owner_tgid = t->tgid;
    b->owner_proc = t->proc;
    pair_objects(a, b);
    int64_t fa = obj_install(t, a, fd_flags);
    int64_t fb = fa >= 0 ? obj_install(t, b, fd_flags) : -LX_EMFILE;
    if (fa < 0 || fb < 0) {
        if (fa >= 0)
            fd_close(t, (int)fa);
        else
            ipc_unref(FD_IPC_ENCODE(obj_index(a)));
        if (fb < 0)
            ipc_unref(FD_IPC_ENCODE(obj_index(b)));
        return fa < 0 ? fa : fb;
    }
    fds_out[0] = (int)fa;
    fds_out[1] = (int)fb;
    return 0;
}

int64_t ipc_bind(task_t *t, int encoded, const uint8_t *addr,
                 uint32_t addrlen)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (o->bound || o->connected)
        return -LX_EINVAL;
    ipc_sockaddr_t a;
    int64_t rc = ipc_parse_addr(addr, addrlen, &a);
    if (rc != 0)
        return rc;
    if (a.family != o->domain)
        return -LX_EAFNOSUPPORT;
    if (o->domain == AF_UNIX_) {
        mutex_lock(&g_bind_mutex);
        if (a.abstract) {
            if (find_unix_bound(a.path, 1, 0)) {
                mutex_unlock(&g_bind_mutex);
                return -LX_EADDRINUSE;
            }
            ipc_key_copy(o->bind_key, a.path);
            o->bind_abstract = 1;
            o->bound = 1;
            mutex_unlock(&g_bind_mutex);
            return 0;
        }
        /* Canonicalise parent symlinks (final component kept):
         * the registry key is the real path, so connect through
         * any symlink to it resolves to the same key. */
        char canon[128];
        int rc = vfs_resolve_path(t, a.path, canon, sizeof(canon),
                                  0);
        if (rc != 0) {
            mutex_unlock(&g_bind_mutex);
            return tushi_to_lx(rc);
        }
        if (find_unix_bound(canon, 0, 0)) {
            mutex_unlock(&g_bind_mutex);
            return -LX_EADDRINUSE;
        }
        tushi_stat_t st;
        if (vfs_lstat_path(t, canon, &st) == 0) {
            /* Anything already there -- file, dir or dangling
             * symlink -- is EADDRINUSE like Linux. (stat()
             * would miss a dangling link and O_CREAT would
             * create its target: audit swarm2 G.) */
            mutex_unlock(&g_bind_mutex);
            return -LX_EADDRINUSE;
        }
        /* Create the socket file: mode 0777 & ~umask, owned by
         * the binder. TushiFS has no socket inode type, so it
         * is a regular empty file in stat (declared). Its
         * inode+generation are the socket identity connect()
         * and sendto() verify, with write permission. */
        int64_t fd = vfs_open_path(
            t, canon, TUSHI_OPEN_CREATE | TUSHI_OPEN_WRITE_ONLY,
            0777, 0);
        if (fd < 0) {
            mutex_unlock(&g_bind_mutex);
            return tushi_to_lx(fd);
        }
        fd_close(t, (int)fd);
        uint32_t gen = 0;
        if (vfs_stat_identity_path(t, canon, &st, &gen) != 0) {
            vfs_unlink_path(t, canon, 0);
            mutex_unlock(&g_bind_mutex);
            return -LX_EIO;
        }
        o->bind_inode = st.inode;
        o->bind_gen = gen;
        ipc_key_copy(o->bind_key, canon);
        o->bind_abstract = 0;
        o->bound = 1;
        mutex_unlock(&g_bind_mutex);
        return 0;
    }
    /* AF_INET */
    if (!is_local_ip(a.ip))
        return -LX_EADDRNOTAVAIL;
    if (a.port && a.port < 1024 && t->uid != 0)
        return -LX_EACCES;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (a.port) {
        ipc_obj_t *other = find_inet_bound(a.ip, a.port, o->type);
        if (other && !(o->type == SOCK_DGRAM_ && o->reuseaddr &&
                       other->reuseaddr)) {
            if (fl & (1ULL << 9))
                hal_sti();
            return -LX_EADDRINUSE;
        }
    } else {
        a.port = alloc_ephemeral(o->type);
        if (!a.port) {
            if (fl & (1ULL << 9))
                hal_sti();
            return -LX_EADDRNOTAVAIL;
        }
    }
    o->bind_ip = a.ip;
    o->bind_port = a.port;
    o->bound = 1;
    if (fl & (1ULL << 9))
        hal_sti();
    /* Bound to our external address, UDP: open the wire endpoint
     * now so unsolicited datagrams queue. Wildcard/loopback
     * binds stay local; an external endpoint joins lazily on
     * first external send/connect (same port). */
    const net_info_t *ni = net_info();
    if (o->type == SOCK_DGRAM_ && ni && ni->ip && a.ip == ni->ip) {
        int handle = 0;
        uint16_t local = 0;
        int nrc = net_udp_open(a.port, &handle, &local);
        if (nrc != NET_OK) {
            o->bound = 0;
            o->bind_port = 0;
            return nrc == NET_ERR_INVAL ? -LX_EADDRINUSE
                                        : net_to_lx(nrc);
        }
        o->net_handle = handle;
        o->ext_kind = 2;
    }
    return 0;
}

int64_t ipc_listen(task_t *t, int encoded, int backlog)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (o->type != SOCK_STREAM_)
        return -LX_EOPNOTSUPP;
    if (!o->bound)
        return -LX_EINVAL;
    /* External TCP listen/accept is not implemented (client
     * only, declared): refuse honestly instead of faking a
     * listener the wire never reaches. Loopback/wildcard
     * listeners are local and work. */
    const net_info_t *ni = net_info();
    if (o->domain == AF_INET_ && ni && ni->ip &&
        o->bind_ip == ni->ip)
        return -LX_EOPNOTSUPP;
    if (backlog < 1)
        backlog = 1;
    if (backlog > ACCEPT_MAX)
        backlog = ACCEPT_MAX;
    o->backlog = backlog;
    o->listening = 1;
    return 0;
}

/* ---------------- connect/accept/shutdown ---------------- */

static int64_t connect_stream(task_t *t, ipc_obj_t *o, int fd_flags,
                              ipc_obj_t *listener)
{
    if (!listener->listening)
        return -LX_ECONNREFUSED;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        int full = listener->accept_len >= listener->backlog;
        int dead = !listener->listening;
        if (fl & (1ULL << 9))
            hal_sti();
        if (dead)
            return -LX_ECONNREFUSED;
        if (!full)
            break;
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
    ipc_obj_t *server = socket_obj_new(o->domain, SOCK_STREAM_);
    if (!server)
        return -LX_ENOMEM;
    /* Server side inherits the listener's bound address. */
    server->bound = 1;
    ipc_key_copy(server->bind_key, listener->bind_key);
    server->bind_abstract = listener->bind_abstract;
    server->bind_inode = listener->bind_inode;
    server->bind_gen = listener->bind_gen;
    server->owner_tgid = listener->owner_tgid;
    server->owner_proc = listener->owner_proc;
    server->bind_ip = listener->bind_ip;
    server->bind_port = listener->bind_port;
    /* The queued object has no fd yet: its creation ref becomes
     * the accept-queue link ref. */
    server->refs = 0;
    server->link_refs = 1;
    pair_objects(o, server);
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (!listener->listening ||
        listener->accept_len >= listener->backlog) {
        if (fl & (1ULL << 9))
            hal_sti();
        /* Listener closed meanwhile: abort the pair. */
        o->peer_eof = 1;
        o->connected = 0;
        /* Drop queue ref on server via teardown path: */
        fl = hal_read_rflags();
        hal_cli();
        server->link_refs--;
        if (server->refs <= 0 && server->link_refs <= 0) {
            obj_teardown_locked(server);
            server->used = 0;
            server->kind = KIND_NONE;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        return -LX_ECONNREFUSED;
    }
    int tail = (listener->accept_head + listener->accept_len) %
               ACCEPT_MAX;
    listener->accept_queue[tail] = obj_index(server);
    listener->accept_len++;
    listener->data_gen++;
    if (fl & (1ULL << 9))
        hal_sti();
    return 0;
}

int64_t ipc_connect(task_t *t, int encoded, int fd_flags,
                    const uint8_t *addr, uint32_t addrlen)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (o->listening)
        return -LX_EINVAL;
    ipc_sockaddr_t a;
    int64_t rc = ipc_parse_addr(addr, addrlen, &a);
    if (rc != 0)
        return rc;
    if (a.family != o->domain)
        return -LX_EAFNOSUPPORT;
    if (o->type == SOCK_STREAM_ && o->connected)
        return -LX_EISCONN;
    if (o->domain == AF_UNIX_) {
        mutex_lock(&g_bind_mutex);
        ipc_obj_t *target = NULL;
        char canon[PATH_KEY_MAX + 20];
        int64_t lrc = unix_lookup(t, &a, &target, canon);
        if (lrc != 0) {
            mutex_unlock(&g_bind_mutex);
            return lrc;
        }
        if (target->type != o->type) {
            ipc_unref(FD_IPC_ENCODE(obj_index(target)));
            mutex_unlock(&g_bind_mutex);
            return -LX_EPROTOTYPE;
        }
        if (o->type == SOCK_DGRAM_) {
            ipc_key_copy(o->peer_key, canon);
            o->peer_port = a.abstract ? 1 : 0; /* flag reuse */
            o->connected = 1;
            ipc_unref(FD_IPC_ENCODE(obj_index(target)));
            mutex_unlock(&g_bind_mutex);
            return 0;
        }
        mutex_unlock(&g_bind_mutex);
        int64_t crc = connect_stream(t, o, fd_flags, target);
        ipc_unref(FD_IPC_ENCODE(obj_index(target)));
        return crc;
    }
    /* AF_INET */
    if (a.port == 0)
        return -LX_EINVAL;
    if (o->connect_pending) {
        /* Second connect while a nonblocking one is in flight:
         * EALREADY, or completion (Linux semantics). */
        net_service();
        int st = net_tcp_state(o->net_handle);
        if (st & NET_TCP_F_CONNECTED) {
            o->connect_pending = 0;
            o->connected = 1;
            return 0;
        }
        if (st & NET_TCP_F_REFUSED) {
            o->connect_pending = 0;
            return -LX_ECONNREFUSED;
        }
        if (st & NET_TCP_F_RESET) {
            o->connect_pending = 0;
            return -LX_ETIMEDOUT;
        }
        return -LX_EALREADY;
    }
    if (!is_local_ip(a.ip)) {
        int64_t erc = ensure_net();
        if (erc != 0)
            return erc;
        if (o->type == SOCK_DGRAM_) {
            /* UDP connect records the peer and opens the wire
             * endpoint (autobind ephemeral when unbound). */
            if (!o->net_handle) {
                int handle = 0;
                uint16_t local = 0;
                int nrc = net_udp_open(
                    o->bound ? o->bind_port : 0, &handle, &local);
                if (nrc != NET_OK)
                    return nrc == NET_ERR_INVAL
                               ? -LX_EADDRINUSE
                               : net_to_lx(nrc);
                o->net_handle = handle;
                o->ext_kind = 2;
                if (!o->bound) {
                    o->bind_ip = 0;
                    o->bind_port = local;
                    o->bound = 1;
                }
            }
            o->peer_ip = a.ip;
            o->peer_port = a.port;
            o->connected = 1;
            return 0;
        }
        /* External TCP client over the persistent endpoint. */
        if (o->net_handle)
            return -LX_EISCONN;
        {
            int handle = 0;
            uint16_t local = 0;
            int nrc = net_tcp_connect_start(
                a.ip, a.port, o->bound ? o->bind_port : 0,
                &handle, &local);
            if (nrc != NET_OK)
                return nrc == NET_ERR_INVAL ? -LX_EADDRINUSE
                                            : net_to_lx(nrc);
            o->net_handle = handle;
            o->ext_kind = 1;
            if (!o->bound) {
                const net_info_t *ni = net_info();
                o->bind_ip = ni ? ni->ip : 0;
                o->bind_port = local;
                o->bound = 1;
            }
            o->peer_ip = a.ip;
            o->peer_port = a.port;
            (void)net_tcp_set_ttl_tos(handle, (uint8_t)o->ttl,
                                      (uint8_t)o->tos);
            if (fd_flags & FD_FLAG_NONBLOCK) {
                o->connect_pending = 1;
                return -LX_EINPROGRESS;
            }
            /* Blocking connect: bounded (SO_SNDTIMEO when set,
             * else 15 s), signal-interruptible, driving the
             * stack each tick. */
            uint64_t deadline = pit_ticks() +
                (o->snd_timeout_ticks ? o->snd_timeout_ticks
                                      : 1500);
            for (;;) {
                net_service();
                int st = net_tcp_state(handle);
                if (st & NET_TCP_F_CONNECTED) {
                    o->connected = 1;
                    return 0;
                }
                if (st & NET_TCP_F_REFUSED)
                    return -LX_ECONNREFUSED;
                if (st & NET_TCP_F_RESET)
                    return -LX_ETIMEDOUT;
                if (pit_ticks() >= deadline) {
                    o->connect_pending = 1;
                    return -LX_ETIMEDOUT;
                }
                if (signal_deliverable(t)) {
                    o->connect_pending = 1;
                    return -LX_EINTR;
                }
                task_sleep(1);
            }
        }
    }
    if (!o->bound) {
        o->bind_ip = a.ip == 0x7f000001u ? 0x7f000001u : 0;
        o->bind_port = alloc_ephemeral(o->type);
        if (!o->bind_port)
            return -LX_EADDRNOTAVAIL;
        o->bound = 1;
    }
    ipc_obj_t *target = find_inet_bound(a.ip, a.port, o->type);
    if (o->type == SOCK_DGRAM_) {
        o->peer_ip = a.ip;
        o->peer_port = a.port;
        o->connected = 1;
        return 0; /* UDP connect never probes, like Linux */
    }
    if (!target)
        return -LX_ECONNREFUSED;
    o->peer_ip = a.ip;
    o->peer_port = a.port;
    ipc_ref(FD_IPC_ENCODE(obj_index(target)));
    rc = connect_stream(t, o, fd_flags, target);
    ipc_unref(FD_IPC_ENCODE(obj_index(target)));
    if (rc != 0) {
        o->peer_ip = 0;
        o->peer_port = 0;
    }
    return rc;
}

/* Pop one queued connection: queue link ref becomes the holder
 * ref. Returns the child object index, or -1 when empty. */
static int accept_pop(ipc_obj_t *o)
{
    uint64_t fl = hal_read_rflags();
    hal_cli();
    int idx = -1;
    if (o->accept_len > 0) {
        idx = o->accept_queue[o->accept_head];
        o->accept_head = (o->accept_head + 1) % ACCEPT_MAX;
        o->accept_len--;
        ipc_obj_t *child = &g_objs[idx];
        child->link_refs--;
        child->refs++;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return idx;
}

int64_t ipc_accept(task_t *t, int encoded, int fd_flags,
                   int accept_flags, uint8_t *addr_out,
                   uint32_t addr_cap, uint32_t *addrlen_out)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (!o->listening)
        return -LX_EINVAL;
    for (;;) {
        int idx = accept_pop(o);
        if (idx >= 0) {
            ipc_obj_t *child = &g_objs[idx];
            int64_t fd = obj_install(t, child, accept_flags);
            if (fd < 0) {
                ipc_unref(FD_IPC_ENCODE(idx));
                return fd;
            }
            if (addr_out && addrlen_out) {
                ipc_sockaddr_t a;
                obj_peer_addr(child, &a);
                *addrlen_out = ipc_format_addr(&a, addr_out, addr_cap);
            }
            return fd;
        }
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

int64_t ipc_shutdown(task_t *t, int encoded, int how)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (how < 0 || how > 2)
        return -LX_EINVAL;
    if (!o->connected && !o->connect_pending &&
        o->type == SOCK_STREAM_)
        return -LX_ENOTCONN;
    if (o->net_handle && o->ext_kind == 1) {
        if (how == 0 || how == 2) {
            o->rd_shutdown = 1;
            (void)net_tcp_shutdown_rd(o->net_handle);
        }
        if (how == 1 || how == 2) {
            o->wr_shutdown = 1;
            (void)net_tcp_shutdown_wr(o->net_handle);
        }
        return 0;
    }
    if (o->net_handle && o->ext_kind == 2) {
        if (how == 0 || how == 2)
            o->rd_shutdown = 1;
        if (how == 1 || how == 2)
            o->wr_shutdown = 1;
        return 0;
    }
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (how == 0 || how == 2) { /* RD */
        o->rd_shutdown = 1;
        o->slen = 0;
        o->dgram_len = 0;
    }
    if (how == 1 || how == 2) { /* WR */
        o->wr_shutdown = 1;
        ipc_obj_t *p = peer_of(o);
        if (p) {
            p->peer_eof = 1;
            p->data_gen++;
        }
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return 0;
}

/* ---------------- send/recv ---------------- */

/* External TCP send: stop-and-wait segments under the hood;
 * blocking callers wait for ACKs (driving net_service), with
 * SO_SNDTIMEO / nonblock / signal semantics like the local path. */
static int ext_stream_send(task_t *t, ipc_obj_t *o, int nonblock,
                           uint64_t user_buf, const uint8_t *kbuf,
                           uint64_t len, int msg_flags)
{
    if (!o->connected && !o->connect_pending)
        return -LX_ENOTCONN;
    if (o->wr_shutdown)
        return -LX_EPIPE;
    uint64_t done = 0;
    uint64_t deadline = o->snd_timeout_ticks
                            ? pit_ticks() + o->snd_timeout_ticks
                            : UINT64_MAX;
    while (done < len) {
        uint8_t buf[1460];
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (kbuf)
            memcpy(buf, kbuf + done, chunk);
        else if (copy_from_user(buf, user_buf + done, chunk) != 0)
            return done ? (int)done : -LX_EFAULT;
        int nrc = net_tcp_send(o->net_handle, buf, (uint32_t)chunk);
        if (nrc > 0) {
            done += (uint64_t)nrc;
            continue;
        }
        if (nrc == NET_ERR_WOULD_BLOCK) {
            if (done && nonblock)
                return (int)done;
            if (nonblock || pit_ticks() >= deadline)
                return done ? (int)done : -LX_EAGAIN;
            if (signal_deliverable(t))
                return done ? (int)done : -LX_EINTR;
            net_service();
            task_sleep(1);
            continue;
        }
        if (done)
            return (int)done;
        if (!(msg_flags & MSG_NOSIGNAL_))
            signal_send(t, 13); /* SIGPIPE */
        return nrc == NET_ERR_REFUSED ? -LX_ECONNREFUSED
                                      : -LX_EPIPE;
    }
    return (int)done;
}

static int ext_stream_recv(task_t *t, ipc_obj_t *o, int nonblock,
                           uint64_t user_buf, uint8_t *kbuf,
                           uint64_t len, int msg_flags)
{
    if (len == 0)
        return 0;
    if (!kbuf && !user_range_writable(user_buf, len))
        return -LX_EFAULT;
    if (o->rd_shutdown)
        return 0;
    uint64_t done = 0;
    uint64_t deadline = o->rcv_timeout_ticks
                            ? pit_ticks() + o->rcv_timeout_ticks
                            : UINT64_MAX;
    for (;;) {
        uint8_t buf[1460];
        uint64_t want = len - done;
        if (want > sizeof(buf))
            want = sizeof(buf);
        int nrc = net_tcp_recv(o->net_handle, buf, (uint32_t)want,
                               (msg_flags & MSG_PEEK_) != 0);
        if (nrc > 0) {
            if (kbuf)
                memcpy(kbuf + done, buf, (uint64_t)nrc);
            else if (copy_to_user(user_buf + done, buf,
                                  (uint64_t)nrc) != 0)
                return done ? (int)done : -LX_EFAULT;
            done += (uint64_t)nrc;
            if (msg_flags & MSG_PEEK_)
                return (int)done;
            if (done >= len || !(msg_flags & MSG_WAITALL_))
                return (int)done;
            continue;
        }
        if (nrc == 0)
            return (int)done; /* EOF */
        if (nrc != NET_ERR_WOULD_BLOCK) {
            if (done)
                return (int)done;
            return (int)net_to_lx(nrc);
        }
        if (done > 0 && !(msg_flags & MSG_WAITALL_))
            return (int)done;
        if (nonblock || pit_ticks() >= deadline)
            return done ? (int)done : -LX_EAGAIN;
        if (signal_deliverable(t))
            return done ? (int)done : -LX_EINTR;
        net_service();
        task_sleep(1);
    }
}

static int stream_send(task_t *t, ipc_obj_t *o, int nonblock,
                       uint64_t user_buf, const uint8_t *kbuf,
                       uint64_t len, int msg_flags)
{
    if (!o->connected)
        return -LX_ENOTCONN;
    if (o->wr_shutdown)
        return -LX_EPIPE;
    uint64_t done = 0;
    uint64_t deadline = o->snd_timeout_ticks
                            ? pit_ticks() + o->snd_timeout_ticks
                            : UINT64_MAX;
    while (done < len) {
        uint8_t buf[512];
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (kbuf)
            memcpy(buf, kbuf + done, chunk);
        else if (copy_from_user(buf, user_buf + done, chunk) != 0)
            return done ? (int)done : -LX_EFAULT;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        ipc_obj_t *p = peer_of(o);
        if (!p || o->peer_eof) {
            if (fl & (1ULL << 9))
                hal_sti();
            if (done)
                return (int)done;
            if (!(msg_flags & MSG_NOSIGNAL_))
                signal_send(t, 13); /* SIGPIPE */
            return -LX_EPIPE;
        }
        if (p->rd_shutdown) {
            /* Peer shut down reading: data is discarded. */
            if (fl & (1ULL << 9))
                hal_sti();
            return (int)len;
        }
        uint32_t space = STREAM_CAP - p->slen;
        if (space == 0) {
            if (fl & (1ULL << 9))
                hal_sti();
            if (done)
                return (int)done;
            if (nonblock || pit_ticks() >= deadline)
                return -LX_EAGAIN;
            if (signal_deliverable(t))
                return -LX_EINTR;
            task_sleep(1);
            continue;
        }
        if (chunk > space)
            chunk = space;
        uint32_t tail = (p->shead + p->slen) % STREAM_CAP;
        for (uint64_t i = 0; i < chunk; i++)
            p->sbuf[(tail + i) % STREAM_CAP] = buf[i];
        p->slen += (uint32_t)chunk;
        p->data_gen++;
        if (fl & (1ULL << 9))
            hal_sti();
        done += chunk;
    }
    return (int)done;
}

static int stream_recv(task_t *t, ipc_obj_t *o, int nonblock,
                       uint64_t user_buf, uint8_t *kbuf,
                       uint64_t len, int msg_flags)
{
    if (len == 0)
        return 0;
    if (!kbuf && !user_range_writable(user_buf, len))
        return -LX_EFAULT;
    uint64_t done = 0;
    uint64_t deadline = o->rcv_timeout_ticks
                            ? pit_ticks() + o->rcv_timeout_ticks
                            : UINT64_MAX;
    for (;;) {
        uint8_t buf[512];
        uint64_t n = 0;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (o->rd_shutdown) {
            if (fl & (1ULL << 9))
                hal_sti();
            return (int)done; /* EOF */
        }
        if (o->slen > 0) {
            n = len - done < o->slen ? len - done : o->slen;
            if (n > sizeof(buf))
                n = sizeof(buf);
            for (uint64_t i = 0; i < n; i++)
                buf[i] = o->sbuf[(o->shead + i) % STREAM_CAP];
            if (!(msg_flags & MSG_PEEK_)) {
                o->shead = (o->shead + (uint32_t)n) % STREAM_CAP;
                o->slen -= (uint32_t)n;
            }
        }
        int eof = o->slen == 0 && n == 0 && o->peer_eof;
        int reset = o->conn_error == LX_ECONNRESET && o->slen == 0 &&
                    n == 0;
        if (fl & (1ULL << 9))
            hal_sti();
        if (n > 0) {
            if (kbuf)
                memcpy(kbuf + done, buf, n);
            else if (copy_to_user(user_buf + done, buf, n) != 0)
                return done ? (int)done : -LX_EFAULT;
            done += n;
            if (msg_flags & MSG_PEEK_)
                return (int)done;
            if (done >= len || !(msg_flags & MSG_WAITALL_))
                return (int)done;
            continue;
        }
        if (eof)
            return (int)done;
        if (reset && done == 0) {
            o->conn_error = 0;
            return -LX_ECONNRESET;
        }
        if (done > 0 && !(msg_flags & MSG_WAITALL_))
            return (int)done;
        if (nonblock || pit_ticks() >= deadline)
            return done ? (int)done : -LX_EAGAIN;
        if (signal_deliverable(t))
            return done ? (int)done : -LX_EINTR;
        task_sleep(1);
    }
}

/* Enqueue one datagram into target. Sender identity from `o`. */
static int dgram_enqueue(task_t *t, ipc_obj_t *o, ipc_obj_t *target,
                         int nonblock, const uint8_t *data,
                         uint32_t len)
{
    uint64_t deadline = o->snd_timeout_ticks
                            ? pit_ticks() + o->snd_timeout_ticks
                            : UINT64_MAX;
    for (;;) {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (target->rd_shutdown) {
            if (fl & (1ULL << 9))
                hal_sti();
            return (int)len; /* discarded */
        }
        if (target->dgram_len < DGRAM_SLOTS) {
            int tail = (target->dgram_head + target->dgram_len) %
                       DGRAM_SLOTS;
            dgram_t *d = &target->dgrams[tail];
            d->len = (uint16_t)len;
            d->family = (uint8_t)o->domain;
            d->port = o->domain == AF_INET_ ? o->bind_port
                                            : (uint16_t)o->bind_abstract;
            d->ip = o->domain == AF_INET_ && !o->bind_ip
                        ? 0x7f000001u /* autobound: loopback src */
                        : o->bind_ip;
            ipc_key_copy(d->path, o->bound ? o->bind_key : "");
            memcpy(d->data, data, len);
            target->dgram_len++;
            target->data_gen++;
            if (fl & (1ULL << 9))
                hal_sti();
            return (int)len;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (nonblock || pit_ticks() >= deadline)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

static int dgram_send(task_t *t, ipc_obj_t *o, int nonblock,
                      uint64_t user_buf, const uint8_t *kbuf,
                      uint64_t len, int msg_flags,
                      const uint8_t *addr, uint32_t addrlen)
{
    (void)msg_flags;
    /* AF_INET external datagrams may use the full MTU payload;
     * local/unix queues keep DGRAM_MAX (declared). */
    if (len > (o->domain == AF_INET_ ? NET_UDP_MAX_PAYLOAD
                                     : DGRAM_MAX))
        return -LX_EMSGSIZE;
    static uint8_t data[NET_UDP_MAX_PAYLOAD];
    static mutex_t data_mutex;
    /* Bounce buffer serialised: datagrams are copied whole. */
    mutex_lock(&data_mutex);
    if (kbuf && len)
        memcpy(data, kbuf, len);
    else if (len && copy_from_user(data, user_buf, len) != 0) {
        mutex_unlock(&data_mutex);
        return -LX_EFAULT;
    }
    int rc;
    ipc_sockaddr_t a;
    int have_addr = addr != NULL;
    if (have_addr) {
        rc = (int)ipc_parse_addr(addr, addrlen, &a);
        if (rc != 0) {
            mutex_unlock(&data_mutex);
            return rc;
        }
        if (a.family != o->domain) {
            mutex_unlock(&data_mutex);
            return -LX_EAFNOSUPPORT;
        }
    }
    if (o->domain == AF_UNIX_) {
        ipc_obj_t *target = NULL;
        if (have_addr) {
            /* Same identity+write-permission check as stream
             * connect (audit swarm2 G: explicit-address dgram
             * sendto had neither). Target comes back pinned. */
            char canon[PATH_KEY_MAX + 20];
            mutex_lock(&g_bind_mutex);
            int64_t lrc = unix_lookup(t, &a, &target, canon);
            mutex_unlock(&g_bind_mutex);
            if (lrc != 0) {
                mutex_unlock(&data_mutex);
                return (int)lrc;
            }
        } else {
            if (!o->connected) {
                mutex_unlock(&data_mutex);
                return -LX_EDESTADDRREQ;
            }
            /* Connected peer: no pathname check (Linux keeps
             * sending to an unlinked peer), but pin the object
             * so a concurrent close+reuse cannot alias it
             * while dgram_enqueue blocks. */
            mutex_lock(&g_bind_mutex);
            target = peer_of(o);
            if (!target)
                target = find_unix_bound(o->peer_key,
                                         o->peer_port != 0, 0);
            if (target)
                ipc_ref(FD_IPC_ENCODE(obj_index(target)));
            mutex_unlock(&g_bind_mutex);
            if (!target) {
                mutex_unlock(&data_mutex);
                return -LX_ECONNREFUSED;
            }
        }
        if (target->type != SOCK_DGRAM_) {
            ipc_unref(FD_IPC_ENCODE(obj_index(target)));
            mutex_unlock(&data_mutex);
            return -LX_EPROTOTYPE;
        }
        /* Connected peer filter: a dgram socket connected to
         * someone else refuses other senders (declared). */
        if (target->connected && target->peer_key[0] &&
            !(o->bound && ipc_key_eq(target->peer_key, o->bind_key) &&
              (target->peer_port != 0) == o->bind_abstract)) {
            ipc_unref(FD_IPC_ENCODE(obj_index(target)));
            mutex_unlock(&data_mutex);
            return -LX_ECONNREFUSED;
        }
        rc = dgram_enqueue(t, o, target, nonblock, data,
                           (uint32_t)len);
        ipc_unref(FD_IPC_ENCODE(obj_index(target)));
        mutex_unlock(&data_mutex);
        return rc;
    }
    /* AF_INET dgram */
    if (!have_addr) {
        if (!o->connected) {
            mutex_unlock(&data_mutex);
            return -LX_EDESTADDRREQ;
        }
        memset(&a, 0, sizeof(a));
        a.family = AF_INET_;
        a.ip = o->peer_ip;
        a.port = o->peer_port;
    }
    if (a.port == 0) {
        mutex_unlock(&data_mutex);
        return -LX_EINVAL;
    }
    int was_bound = o->bound;
    if (!o->bound) {
        o->bind_ip = 0;
        o->bind_port = alloc_ephemeral(SOCK_DGRAM_);
        o->bound = 1;
    }
    if (is_local_ip(a.ip)) {
        if (len > DGRAM_MAX) {
            mutex_unlock(&data_mutex);
            return -LX_EMSGSIZE; /* local queue cap, declared */
        }
        ipc_obj_t *target = find_inet_bound(a.ip, a.port,
                                            SOCK_DGRAM_);
        if (!target) {
            /* ICMP port-unreachable analogue: a connected socket
             * learns ECONNREFUSED on the next recv. */
            if (o->connected && o->peer_ip == a.ip &&
                o->peer_port == a.port)
                o->conn_error = LX_ECONNREFUSED;
            mutex_unlock(&data_mutex);
            return (int)len;
        }
        if (target->connected &&
            (target->peer_ip != (o->bind_ip ? o->bind_ip
                                            : 0x7f000001u) ||
             target->peer_port != o->bind_port)) {
            mutex_unlock(&data_mutex);
            return (int)len; /* filtered, silently dropped */
        }
        ipc_ref(FD_IPC_ENCODE(obj_index(target)));
        rc = dgram_enqueue(t, o, target, nonblock, data,
                           (uint32_t)len);
        ipc_unref(FD_IPC_ENCODE(obj_index(target)));
        mutex_unlock(&data_mutex);
        return rc;
    }
    /* External UDP over the persistent endpoint (M17): real
     * datagrams on the wire; replies queue in net.c until recv.
     * Broadcast needs SO_BROADCAST, like Linux. */
    if (a.ip == 0xFFFFFFFFu && !o->broadcast) {
        mutex_unlock(&data_mutex);
        return -LX_EACCES;
    }
    {
        int64_t erc = ensure_net();
        if (erc != 0) {
            mutex_unlock(&data_mutex);
            return (int)erc;
        }
        if (!o->net_handle) {
            int handle = 0;
            uint16_t local = 0;
            int nrc = net_udp_open(o->bind_port, &handle, &local);
            if (nrc == NET_ERR_INVAL && !was_bound) {
                /* Autobound port collides with a lingering
                 * endpoint: pick another ephemeral. */
                o->bind_port = alloc_ephemeral(SOCK_DGRAM_);
                nrc = net_udp_open(o->bind_port, &handle, &local);
            }
            if (nrc != NET_OK) {
                mutex_unlock(&data_mutex);
                return nrc == NET_ERR_INVAL ? -LX_EADDRINUSE
                                            : (int)net_to_lx(nrc);
            }
            o->net_handle = handle;
            o->ext_kind = 2;
        }
        uint64_t deadline = o->snd_timeout_ticks
                                ? pit_ticks() + o->snd_timeout_ticks
                                : pit_ticks() + 500;
        for (;;) {
            int nrc = net_udp_send(o->net_handle, a.ip, a.port,
                                   data, (uint32_t)len,
                                   (uint8_t)o->ttl,
                                   (uint8_t)o->tos);
            if (nrc >= 0) {
                mutex_unlock(&data_mutex);
                return (int)len;
            }
            if (nrc != NET_ERR_WOULD_BLOCK) {
                mutex_unlock(&data_mutex);
                return (int)net_to_lx(nrc);
            }
            /* Next-hop ARP unresolved: blocking senders wait
             * (bounded), nonblocking gets EAGAIN (declared). */
            if (nonblock || pit_ticks() >= deadline) {
                mutex_unlock(&data_mutex);
                return -LX_EAGAIN;
            }
            if (signal_deliverable(t)) {
                mutex_unlock(&data_mutex);
                return -LX_EINTR;
            }
            net_service();
            task_sleep(1);
        }
    }
}

static int dgram_recv(task_t *t, ipc_obj_t *o, int nonblock,
                      uint64_t user_buf, uint8_t *kbuf,
                      uint64_t len, int msg_flags,
                      uint8_t *addr_out, uint32_t addr_cap,
                      uint32_t *addrlen_out)
{
    if (!kbuf && len && !user_range_writable(user_buf, len))
        return -LX_EFAULT;
    uint64_t deadline = o->rcv_timeout_ticks
                            ? pit_ticks() + o->rcv_timeout_ticks
                            : UINT64_MAX;
    for (;;) {
        if (o->net_handle && o->ext_kind == 2) {
            net_service();
            /* External queue first when it has data; connected
             * sockets filter to their peer (others discarded). */
            for (;;) {
                uint8_t bounce[NET_UDP_MAX_PAYLOAD];
                uint32_t src_ip = 0, full = 0;
                uint16_t src_port = 0;
                uint32_t cap = len < sizeof(bounce)
                                   ? (uint32_t)len
                                   : (uint32_t)sizeof(bounce);
                int nrc = net_udp_recv(o->net_handle, bounce, cap,
                                       (msg_flags & MSG_PEEK_) != 0,
                                       &src_ip, &src_port, &full);
                if (nrc < 0)
                    break;
                if (o->connected &&
                    (src_ip != o->peer_ip ||
                     src_port != o->peer_port)) {
                    if (msg_flags & MSG_PEEK_) {
                        /* Cannot discard without consuming:
                         * consume and keep looking. */
                        (void)net_udp_recv(o->net_handle, bounce,
                                           0, 0, NULL, NULL,
                                           NULL);
                    }
                    continue;
                }
                if (kbuf && nrc)
                    memcpy(kbuf, bounce, (uint64_t)nrc);
                else if (nrc &&
                         copy_to_user(user_buf, bounce,
                                      (uint64_t)nrc) != 0)
                    return -LX_EFAULT;
                if (addr_out && addrlen_out) {
                    ipc_sockaddr_t a;
                    memset(&a, 0, sizeof(a));
                    a.family = AF_INET_;
                    a.ip = src_ip;
                    a.port = src_port;
                    *addrlen_out = ipc_format_addr(&a, addr_out,
                                               addr_cap);
                }
                return (msg_flags & MSG_TRUNC_) ? (int)full : nrc;
            }
            if (o->connected && !o->conn_error &&
                net_udp_take_error(o->net_handle) ==
                    NET_ERR_REFUSED)
                o->conn_error = LX_ECONNREFUSED;
        }
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (o->dgram_len > 0) {
            dgram_t *d = &o->dgrams[o->dgram_head];
            uint32_t full = d->len;
            uint32_t n = full < len ? full : (uint32_t)len;
            uint8_t bounce[DGRAM_MAX];
            memcpy(bounce, d->data, n);
            ipc_sockaddr_t a;
            memset(&a, 0, sizeof(a));
            a.family = d->family;
            a.port = d->port;
            a.ip = d->ip;
            ipc_key_copy(a.path, d->path);
            if (a.family == AF_UNIX_) {
                a.abstract = d->port != 0;
                a.port = 0;
            }
            if (!(msg_flags & MSG_PEEK_)) {
                o->dgram_head = (o->dgram_head + 1) % DGRAM_SLOTS;
                o->dgram_len--;
            }
            if (fl & (1ULL << 9))
                hal_sti();
            if (kbuf && n)
                memcpy(kbuf, bounce, n);
            else if (n && copy_to_user(user_buf, bounce, n) != 0)
                return -LX_EFAULT;
            if (addr_out && addrlen_out)
                *addrlen_out = ipc_format_addr(&a, addr_out, addr_cap);
            return (msg_flags & MSG_TRUNC_) ? (int)full : (int)n;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (o->rd_shutdown)
            return 0;
        if (o->conn_error) {
            int e = o->conn_error;
            o->conn_error = 0;
            return -e;
        }
        if (nonblock || pit_ticks() >= deadline)
            return -LX_EAGAIN;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

static int64_t ipc_send_common(task_t *t, int encoded, int fd_flags,
                               uint64_t user_buf,
                               const uint8_t *kbuf, uint64_t len,
                               int msg_flags, const uint8_t *addr,
                               uint32_t addrlen)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (msg_flags & ~MSG_SUPPORTED_)
        return -LX_EINVAL;
    if (len > 0x100000)
        return -LX_EMSGSIZE;
    int nonblock = (fd_flags & FD_FLAG_NONBLOCK) ||
                   (msg_flags & MSG_DONTWAIT_);
    if (o->type == SOCK_STREAM_) {
        if (addr)
            return -LX_EISCONN;
        if (o->net_handle && o->ext_kind == 1)
            return ext_stream_send(t, o, nonblock, user_buf, kbuf,
                                   len, msg_flags);
        return stream_send(t, o, nonblock, user_buf, kbuf, len,
                           msg_flags);
    }
    return dgram_send(t, o, nonblock, user_buf, kbuf, len,
                      msg_flags, addr, addrlen);
}

int64_t ipc_send(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len, int msg_flags,
                 const uint8_t *addr, uint32_t addrlen)
{
    return ipc_send_common(t, encoded, fd_flags, user_buf, NULL,
                           len, msg_flags, addr, addrlen);
}

int64_t ipc_send_kernel(task_t *t, int encoded, int fd_flags,
                        const uint8_t *kbuf, uint64_t len,
                        int msg_flags, const uint8_t *addr,
                        uint32_t addrlen)
{
    return ipc_send_common(t, encoded, fd_flags, 0, kbuf, len,
                           msg_flags, addr, addrlen);
}

static int64_t ipc_recv_common(task_t *t, int encoded, int fd_flags,
                               uint64_t user_buf, uint8_t *kbuf,
                               uint64_t len, int msg_flags,
                               uint8_t *addr_out, uint32_t addr_cap,
                               uint32_t *addrlen_out)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (msg_flags & ~MSG_SUPPORTED_)
        return -LX_EINVAL;
    if (len > 0x100000)
        len = 0x100000;
    int nonblock = (fd_flags & FD_FLAG_NONBLOCK) ||
                   (msg_flags & MSG_DONTWAIT_);
    if (o->type == SOCK_STREAM_) {
        int rc = (o->net_handle && o->ext_kind == 1)
                     ? ext_stream_recv(t, o, nonblock, user_buf,
                                       kbuf, len, msg_flags)
                     : stream_recv(t, o, nonblock, user_buf, kbuf,
                                   len, msg_flags);
        if (rc >= 0 && addr_out && addrlen_out) {
            ipc_sockaddr_t a;
            obj_peer_addr(o, &a);
            *addrlen_out = ipc_format_addr(&a, addr_out, addr_cap);
        }
        return rc;
    }
    return dgram_recv(t, o, nonblock, user_buf, kbuf, len,
                      msg_flags, addr_out, addr_cap, addrlen_out);
}

int64_t ipc_recv(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len, int msg_flags,
                 uint8_t *addr_out, uint32_t addr_cap,
                 uint32_t *addrlen_out)
{
    return ipc_recv_common(t, encoded, fd_flags, user_buf, NULL,
                           len, msg_flags, addr_out, addr_cap,
                           addrlen_out);
}

int64_t ipc_recv_kernel(task_t *t, int encoded, int fd_flags,
                        uint8_t *kbuf, uint64_t len, int msg_flags,
                        uint8_t *addr_out, uint32_t addr_cap,
                        uint32_t *addrlen_out)
{
    return ipc_recv_common(t, encoded, fd_flags, 0, kbuf, len,
                           msg_flags, addr_out, addr_cap,
                           addrlen_out);
}

int64_t ipc_read(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return -LX_EBADF;
    switch (o->kind) {
    case KIND_EVENTFD:
        return eventfd_read(t, o, fd_flags, user_buf, len);
    case KIND_TIMERFD:
        return timerfd_read(t, o, fd_flags, user_buf, len);
    case KIND_SIGNALFD:
        return signalfd_read(t, o, fd_flags, user_buf, len);
    case KIND_EPOLL:
        return -LX_EINVAL;
    case KIND_SOCKET:
        return ipc_recv(t, encoded, fd_flags, user_buf, len, 0,
                        NULL, 0, NULL);
    default:
        return -LX_EBADF;
    }
}

int64_t ipc_write(task_t *t, int encoded, int fd_flags,
                  uint64_t user_buf, uint64_t len)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o)
        return -LX_EBADF;
    switch (o->kind) {
    case KIND_EVENTFD:
        return eventfd_write(t, o, fd_flags, user_buf, len);
    case KIND_TIMERFD:
    case KIND_SIGNALFD:
    case KIND_EPOLL:
        return -LX_EINVAL;
    case KIND_SOCKET: {
        int rc = (int)ipc_send(t, encoded, fd_flags, user_buf, len,
                               0, NULL, 0);
        return rc;
    }
    default:
        return -LX_EBADF;
    }
}

/* ---------------- names + options ---------------- */

int64_t ipc_getsockname(task_t *t, int encoded, uint8_t *addr_out,
                        uint32_t addr_cap, uint32_t *addrlen_out)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    ipc_sockaddr_t a;
    obj_local_addr(o, &a);
    *addrlen_out = ipc_format_addr(&a, addr_out, addr_cap);
    return 0;
}

int64_t ipc_getpeername(task_t *t, int encoded, uint8_t *addr_out,
                        uint32_t addr_cap, uint32_t *addrlen_out)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (!o->connected && !o->connect_pending)
        return -LX_ENOTCONN;
    ipc_sockaddr_t a;
    obj_peer_addr(o, &a);
    *addrlen_out = ipc_format_addr(&a, addr_out, addr_cap);
    return 0;
}

#define SOL_SOCKET_ 1
#define SO_DEBUG_ 1
#define SO_REUSEADDR_ 2
#define SO_TYPE_ 3
#define SO_ERROR_ 4
#define SO_DONTROUTE_ 5
#define SO_BROADCAST_ 6
#define SO_SNDBUF_ 7
#define SO_RCVBUF_ 8
#define SO_KEEPALIVE_ 9
#define SO_OOBINLINE_ 10
#define SO_PRIORITY_ 12
#define SO_LINGER_ 13
#define SO_REUSEPORT_ 15
#define SO_RCVLOWAT_ 18
#define SO_SNDLOWAT_ 19
#define SO_RCVTIMEO_ 20
#define SO_SNDTIMEO_ 21
#define SO_DOMAIN_ 39
#define SO_PROTOCOL_ 38
#define IPPROTO_IP_ 0
#define IP_TOS_ 1
#define IP_TTL_ 2
#define IPPROTO_TCP_ 6
#define TCP_NODELAY_ 1
#define TCP_MAXSEG_ 2
#define TCP_KEEPIDLE_ 4
#define TCP_KEEPINTVL_ 5
#define TCP_KEEPCNT_ 6

int64_t ipc_setsockopt(task_t *t, int encoded, int level,
                       int optname, const uint8_t *optval,
                       uint32_t optlen)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    if (level == IPPROTO_TCP_) {
        if (o->domain != AF_INET_ || o->type != SOCK_STREAM_)
            return -LX_ENOPROTOOPT;
        if (optlen < 4)
            return -LX_EINVAL;
        int32_t v;
        memcpy(&v, optval, 4);
        switch (optname) {
        case TCP_NODELAY_: o->nodelay = v != 0; return 0;
        /* Keepalive timings stored/reported; this stack sends
         * no probes (declared in docs/LINUX_SYSCALL_STATUS.md). */
        case TCP_KEEPIDLE_:
            if (v < 1) return -LX_EINVAL;
            o->keepidle = v; return 0;
        case TCP_KEEPINTVL_:
            if (v < 1) return -LX_EINVAL;
            o->keepintvl = v; return 0;
        case TCP_KEEPCNT_:
            if (v < 1) return -LX_EINVAL;
            o->keepcnt = v; return 0;
        default: return -LX_ENOPROTOOPT;
        }
    }
    if (level == IPPROTO_IP_) {
        if (o->domain != AF_INET_)
            return -LX_ENOPROTOOPT;
        if (optlen < 4)
            return -LX_EINVAL;
        int32_t v;
        memcpy(&v, optval, 4);
        switch (optname) {
        case IP_TTL_:
            if (v < 1 || v > 255)
                return -LX_EINVAL;
            o->ttl = v;
            break;
        case IP_TOS_:
            if (v < 0 || v > 255)
                return -LX_EINVAL;
            o->tos = v;
            break;
        default: return -LX_ENOPROTOOPT;
        }
        if (o->net_handle && o->ext_kind == 1)
            (void)net_tcp_set_ttl_tos(o->net_handle,
                                      (uint8_t)o->ttl,
                                      (uint8_t)o->tos);
        return 0;
    }
    if (level != SOL_SOCKET_)
        return -LX_ENOPROTOOPT;
    switch (optname) {
    case SO_REUSEADDR_:
    case SO_KEEPALIVE_:
    case SO_BROADCAST_:
    case SO_DONTROUTE_:
    case SO_OOBINLINE_:
    case SO_DEBUG_:
    case SO_REUSEPORT_: {
        if (optlen < 4)
            return -LX_EINVAL;
        int32_t v;
        memcpy(&v, optval, 4);
        if (optname == SO_REUSEADDR_)
            o->reuseaddr = v != 0;
        else if (optname == SO_KEEPALIVE_)
            o->keepalive = v != 0;
        else if (optname == SO_BROADCAST_)
            o->broadcast = v != 0;
        /* DONTROUTE/OOBINLINE/DEBUG/REUSEPORT: accepted and
         * reported as set only via the flags above where they
         * have an effect; routing is single-homed anyway. */
        return 0;
    }
    case SO_PRIORITY_:
    case SO_RCVLOWAT_:
    case SO_SNDLOWAT_: {
        if (optlen < 4)
            return -LX_EINVAL;
        int32_t v;
        memcpy(&v, optval, 4);
        if (v < 0)
            return -LX_EINVAL;
        if (optname == SO_PRIORITY_)
            o->priority = v;
        else if (optname == SO_RCVLOWAT_)
            o->rcvlowat = v ? v : 1;
        else
            o->sndlowat = v ? v : 1;
        return 0;
    }
    case SO_LINGER_: {
        if (optlen < 8)
            return -LX_EINVAL;
        int32_t on, sec;
        memcpy(&on, optval, 4);
        memcpy(&sec, optval + 4, 4);
        if (sec < 0)
            return -LX_EINVAL;
        o->linger_on = on != 0;
        o->linger_sec = sec;
        return 0;
    }
    case SO_RCVBUF_:
    case SO_SNDBUF_: {
        if (optlen < 4)
            return -LX_EINVAL;
        int32_t v;
        memcpy(&v, optval, 4);
        if (v < 256)
            v = 256;
        if (v > NET_TCP_RX_CAP)
            v = NET_TCP_RX_CAP;
        /* Stored/reported; ring capacities are fixed (local
         * STREAM_CAP, external NET_TCP_RX_CAP; declared). */
        if (optname == SO_RCVBUF_)
            o->rcvbuf = v;
        else
            o->sndbuf = v;
        return 0;
    }
    case SO_RCVTIMEO_:
    case SO_SNDTIMEO_: {
        if (optlen < 16)
            return -LX_EINVAL;
        int64_t sec, usec;
        memcpy(&sec, optval, 8);
        memcpy(&usec, optval + 8, 8);
        if (sec < 0 || usec < 0 || usec >= 1000000)
            return -LX_EINVAL;
        uint64_t ticks = (uint64_t)sec * 100 +
                         ((uint64_t)usec + 9999) / 10000;
        if (optname == SO_RCVTIMEO_)
            o->rcv_timeout_ticks = ticks;
        else
            o->snd_timeout_ticks = ticks;
        return 0;
    }
    default:
        return -LX_ENOPROTOOPT;
    }
}

int64_t ipc_getsockopt(task_t *t, int encoded, int level,
                       int optname, uint8_t *optval,
                       uint32_t *optlen)
{
    (void)t;
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET)
        return -LX_EBADF;
    int32_t v;
    if (level == IPPROTO_TCP_) {
        if (o->domain != AF_INET_ || o->type != SOCK_STREAM_)
            return -LX_ENOPROTOOPT;
        switch (optname) {
        case TCP_NODELAY_: v = o->nodelay; break;
        case TCP_MAXSEG_:
            v = (o->net_handle && o->ext_kind == 1)
                    ? net_tcp_mss(o->net_handle)
                    : 1460;
            if (!v)
                v = 536;
            break;
        case TCP_KEEPIDLE_: v = o->keepidle; break;
        case TCP_KEEPINTVL_: v = o->keepintvl; break;
        case TCP_KEEPCNT_: v = o->keepcnt; break;
        default: return -LX_ENOPROTOOPT;
        }
    } else if (level == IPPROTO_IP_) {
        if (o->domain != AF_INET_)
            return -LX_ENOPROTOOPT;
        switch (optname) {
        case IP_TTL_: v = o->ttl; break;
        case IP_TOS_: v = o->tos; break;
        default: return -LX_ENOPROTOOPT;
        }
    } else if (level == SOL_SOCKET_) {
        switch (optname) {
        case SO_REUSEADDR_: v = o->reuseaddr; break;
        case SO_KEEPALIVE_: v = o->keepalive; break;
        case SO_BROADCAST_: v = o->broadcast; break;
        case SO_PRIORITY_: v = o->priority; break;
        case SO_RCVLOWAT_: v = o->rcvlowat ? o->rcvlowat : 1; break;
        case SO_SNDLOWAT_: v = o->sndlowat ? o->sndlowat : 1; break;
        case SO_LINGER_: {
            if (*optlen < 8)
                return -LX_EINVAL;
            int32_t on = o->linger_on, sec = o->linger_sec;
            memcpy(optval, &on, 4);
            memcpy(optval + 4, &sec, 4);
            *optlen = 8;
            return 0;
        }
        case SO_TYPE_: v = o->type; break;
        case SO_DOMAIN_: v = o->domain; break;
        case SO_PROTOCOL_:
            v = o->domain == AF_INET_
                    ? (o->type == SOCK_STREAM_ ? 6 : 17)
                    : 0;
            break;
        case SO_RCVBUF_: v = o->rcvbuf; break;
        case SO_SNDBUF_: v = o->sndbuf; break;
        case SO_ERROR_:
            if (o->connect_pending && o->net_handle) {
                net_service();
                int st = net_tcp_state(o->net_handle);
                if (st & NET_TCP_F_CONNECTED) {
                    o->connect_pending = 0;
                    o->connected = 1;
                } else if (st & NET_TCP_F_REFUSED) {
                    o->connect_pending = 0;
                    o->conn_error = LX_ECONNREFUSED;
                } else if (st & NET_TCP_F_RESET) {
                    o->connect_pending = 0;
                    o->conn_error = LX_ETIMEDOUT;
                }
            }
            v = o->conn_error;
            o->conn_error = 0;
            break;
        case SO_RCVTIMEO_:
        case SO_SNDTIMEO_: {
            if (*optlen < 16)
                return -LX_EINVAL;
            uint64_t ticks = optname == SO_RCVTIMEO_
                                 ? o->rcv_timeout_ticks
                                 : o->snd_timeout_ticks;
            int64_t sec = (int64_t)(ticks / 100);
            int64_t usec = (int64_t)(ticks % 100) * 10000;
            memcpy(optval, &sec, 8);
            memcpy(optval + 8, &usec, 8);
            *optlen = 16;
            return 0;
        }
        default:
            return -LX_ENOPROTOOPT;
        }
    } else {
        return -LX_ENOPROTOOPT;
    }
    if (*optlen < 4)
        return -LX_EINVAL;
    memcpy(optval, &v, 4);
    *optlen = 4;
    return 0;
}

/* ---------------- epoll ---------------- */

int64_t ipc_epoll_ctl(task_t *t, int ep_encoded, int op,
                      int target_fd, int target_encoded,
                      uint32_t events, uint64_t data)
{
    (void)t;
    ipc_obj_t *ep = obj_of(ep_encoded);
    if (!ep || ep->kind != KIND_EPOLL)
        return -LX_EINVAL;
    if (target_encoded == ep_encoded)
        return -LX_EINVAL;
    /* Nested epoll refused (declared): poll recursion cycles
     * would otherwise be constructible. */
    ipc_obj_t *target = obj_of(target_encoded);
    if (target && target->kind == KIND_EPOLL)
        return -LX_EINVAL;
    if (op == 1) { /* ADD */
        if (events & ~(uint32_t)(POLLIN_ | POLLPRI_ | POLLOUT_ |
                                 POLLERR_ | POLLHUP_ |
                                 EPOLLRDHUP_ | EPOLLET_ |
                                 EPOLLONESHOT_))
            return -LX_EINVAL;
        epoll_entry_t *free_slot = NULL;
        for (int i = 0; i < EPOLL_ENTRIES; i++) {
            epoll_entry_t *e = &ep->entries[i];
            if (e->used && e->target_fd == target_fd &&
                e->target_encoded == target_encoded)
                return -LX_EEXIST;
            if (!e->used && !free_slot)
                free_slot = e;
        }
        if (!free_slot)
            return -LX_ENOMEM;
        free_slot->used = 1;
        free_slot->target_fd = target_fd;
        free_slot->target_encoded = target_encoded;
        free_slot->target_gen = ipc_generation(target_encoded);
        free_slot->events = events;
        free_slot->data = data;
        free_slot->last_ready = 0;
        free_slot->armed = 1;
        return 0;
    }
    if (op == 3) { /* MOD */
        if (events & ~(uint32_t)(POLLIN_ | POLLPRI_ | POLLOUT_ |
                                 POLLERR_ | POLLHUP_ |
                                 EPOLLRDHUP_ | EPOLLET_ |
                                 EPOLLONESHOT_))
            return -LX_EINVAL;
        for (int i = 0; i < EPOLL_ENTRIES; i++) {
            epoll_entry_t *e = &ep->entries[i];
            if (e->used && e->target_fd == target_fd &&
                e->target_encoded == target_encoded) {
                e->events = events;
                e->data = data;
                e->last_ready = 0; /* MOD re-reports, like Linux */
                e->armed = 1;
                return 0;
            }
        }
        return -LX_ENOENT;
    }
    if (op == 2) { /* DEL */
        for (int i = 0; i < EPOLL_ENTRIES; i++) {
            epoll_entry_t *e = &ep->entries[i];
            if (e->used && e->target_fd == target_fd &&
                e->target_encoded == target_encoded) {
                e->used = 0;
                return 0;
            }
        }
        return -LX_ENOENT;
    }
    return -LX_EINVAL;
}

int64_t ipc_epoll_wait(task_t *t, int ep_encoded, uint8_t *out,
                       int maxevents, int64_t timeout_ms)
{
    ipc_obj_t *ep = obj_of(ep_encoded);
    if (!ep || ep->kind != KIND_EPOLL)
        return -LX_EINVAL;
    if (maxevents <= 0)
        return -LX_EINVAL;
    uint64_t deadline = timeout_ms < 0
                            ? UINT64_MAX
                            : pit_ticks() +
                                  ((uint64_t)timeout_ms + 9) / 10;
    for (;;) {
        int ready = 0;
        for (int i = 0; i < EPOLL_ENTRIES && ready < maxevents;
             i++) {
            epoll_entry_t *e = &ep->entries[i];
            if (!e->used || !e->armed)
                continue;
            /* The watched object must still be the same one:
             * fd slot snapshot + generation for ipc objects. A
             * closed target silently leaves the set, like Linux
             * removing it on last close. */
            if (e->target_fd < 0 || e->target_fd >= TASK_FD_MAX ||
                t->fds[e->target_fd] != e->target_encoded) {
                e->last_ready = 0;
                continue;
            }
            if (FD_IS_IPC(e->target_encoded) &&
                ipc_generation(e->target_encoded) != e->target_gen) {
                e->last_ready = 0;
                continue;
            }
            int rev = fd_poll(t, e->target_fd, (int)e->events);
            uint32_t report = 0;
            if (rev & POLLIN_ && e->events & POLLIN_)
                report |= POLLIN_;
            if (rev & POLLOUT_ && e->events & POLLOUT_)
                report |= POLLOUT_;
            if (rev & POLLERR_)
                report |= POLLERR_;
            if (rev & POLLHUP_) {
                report |= POLLHUP_;
                if (e->events & EPOLLRDHUP_)
                    report |= EPOLLRDHUP_;
            }
            if (!report) {
                e->last_ready = 0;
                continue;
            }
            uint32_t gen = fd_data_gen(t, e->target_fd);
            if ((e->events & EPOLLET_) && e->last_ready &&
                gen == e->last_gen)
                continue; /* edge already reported, no new data */
            e->last_ready = 1;
            e->last_gen = gen;
            if (e->events & EPOLLONESHOT_)
                e->armed = 0;
            /* packed struct epoll_event: u32 events, u64 data */
            memcpy(out + ready * 12, &report, 4);
            memcpy(out + ready * 12 + 4, &e->data, 8);
            ready++;
        }
        if (ready > 0)
            return ready;
        if (pit_ticks() >= deadline)
            return 0;
        if (signal_deliverable(t))
            return -LX_EINTR;
        task_sleep(1);
    }
}

/* ---------------- kernel-owned endpoints ----------------
 * See ipc_sock.h. Used by the Wayland display bridge: the client
 * side is an ordinary AF_UNIX socket in the client's fd table;
 * the listener and the accepted server endpoint are held here. */

int64_t ipc_kernel_unix_listen(task_t *t, const char *path,
                               int backlog)
{
    ipc_obj_t *o = socket_obj_new(AF_UNIX_, SOCK_STREAM_);
    if (!o)
        return -LX_ENOMEM;
    o->owner_tgid = t->tgid;
    o->owner_proc = t->proc;
    int encoded = FD_IPC_ENCODE(obj_index(o));
    uint8_t addr[2 + PATH_KEY_MAX];
    memset(addr, 0, sizeof(addr));
    addr[0] = AF_UNIX_;
    uint32_t n = 0;
    while (path[n] && n < PATH_KEY_MAX - 1) {
        addr[2 + n] = (uint8_t)path[n];
        n++;
    }
    int64_t rc = ipc_bind(t, encoded, addr, 2 + n + 1);
    if (rc == 0)
        rc = ipc_listen(t, encoded, backlog);
    if (rc != 0) {
        ipc_unref(encoded);
        return rc;
    }
    return encoded;
}

int64_t ipc_kernel_accept(int listener_encoded)
{
    ipc_obj_t *o = obj_of(listener_encoded);
    if (!o || o->kind != KIND_SOCKET || !o->listening)
        return -LX_EINVAL;
    int idx = accept_pop(o);
    if (idx < 0)
        return -LX_EAGAIN;
    return FD_IPC_ENCODE(idx);
}

int64_t ipc_kernel_send(int encoded, const uint8_t *buf,
                        uint64_t len)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET || o->type != SOCK_STREAM_)
        return -LX_EBADF;
    /* All-or-nothing: the bridge retries a whole fragment on
     * EAGAIN, a partial copy would duplicate bytes. */
    uint64_t fl = hal_read_rflags();
    hal_cli();
    ipc_obj_t *peer = peer_of(o);
    int full = peer && !peer->rd_shutdown &&
               len > STREAM_CAP - peer->slen;
    if (fl & (1ULL << 9))
        hal_sti();
    if (full)
        return -LX_EAGAIN;
    return stream_send(task_current(), o, 1, 0, buf, len,
                       MSG_NOSIGNAL_);
}

int64_t ipc_kernel_recv(int encoded, uint8_t *buf, uint64_t len)
{
    ipc_obj_t *o = obj_of(encoded);
    if (!o || o->kind != KIND_SOCKET || o->type != SOCK_STREAM_)
        return -LX_EBADF;
    return stream_recv(task_current(), o, 1, 0, buf, len, 0);
}

void ipc_kernel_close(int encoded)
{
    ipc_unref(encoded);
}

int ipc_peer_owner(int encoded, int *tgid, void **proc)
{
    ipc_obj_t *o = obj_of(encoded);
    ipc_obj_t *p = o ? peer_of(o) : NULL;
    if (!p)
        return -1;
    *tgid = p->owner_tgid;
    *proc = p->owner_proc;
    return 0;
}

int ipc_peer_encoded(int encoded)
{
    ipc_obj_t *o = obj_of(encoded);
    ipc_obj_t *p = o ? peer_of(o) : NULL;
    return p ? FD_IPC_ENCODE(obj_index(p)) : 0;
}
