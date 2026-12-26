/* musl Wayland subset client (SWARM track F, docs/WAYLAND.md).
 * No libwayland in the musl toolchain: this speaks the real
 * Wayland wire protocol by hand over AF_UNIX wayland-0, draws a
 * magenta/cyan checker into a memfd wl_shm buffer passed with
 * SCM_RIGHTS, acks xdg configure, waits frame callback + buffer
 * release, then waits for a real wl_keyboard.key event (the boot
 * test injects PS/2 input) before closing cleanly.
 * Markers: WAYLAND-CLIENT-OK, WAYLAND-READY, WAYLAND-INPUT-OK,
 * WAYLAND-CLIENT-DONE; exit 39. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include "musl_common.h"

static int g_sock;
static uint32_t g_next_id = 2;
static uint8_t g_in[8192];
static uint32_t g_inlen;

/* discovered globals */
static struct { uint32_t name, version; char iface[32]; } g_globals[16];
static int g_nglobals;
static uint32_t id_registry, id_compositor, id_shm, id_xdg, id_seat;
static uint32_t id_surface, id_xdg_surface, id_toplevel;
static uint32_t id_pointer, id_keyboard, id_pool, id_buffer;
static uint32_t id_frame_cb;
static int cfg_w, cfg_h;
static uint32_t cfg_serial;
static int have_configure, frame_done, buffer_released;
static int key_code = -1, pointer_events, sync_done;
static int proto_error;

static uint32_t new_id(void) { return g_next_id++; }

/* ---- message builder ---- */
typedef struct { uint8_t buf[512]; uint32_t len; } msg_t;
static void m_begin(msg_t *m, uint32_t id, uint16_t opcode)
{
    m->len = 8;
    memcpy(m->buf, &id, 4);
    uint32_t hdr2 = opcode;
    memcpy(m->buf + 4, &hdr2, 4);
}
static void m_u32(msg_t *m, uint32_t v)
{
    memcpy(m->buf + m->len, &v, 4);
    m->len += 4;
}
static void m_string(msg_t *m, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    m_u32(m, n);
    uint32_t padded = (n + 3) & ~3u;
    memset(m->buf + m->len, 0, padded);
    memcpy(m->buf + m->len, s, n);
    m->len += padded;
}
static void m_finish(msg_t *m)
{
    uint32_t hdr2 = (m->len << 16) | (m->buf[4] | (m->buf[5] << 8));
    memcpy(m->buf + 4, &hdr2, 4);
}
static int m_send(msg_t *m)
{
    m_finish(m);
    uint32_t done = 0;
    while (done < m->len) {
        ssize_t n = write(g_sock, m->buf + done, m->len - done);
        if (n <= 0)
            return -1;
        done += (uint32_t)n;
    }
    return 0;
}
static int m_send_fd(msg_t *m, int fd)
{
    m_finish(m);
    struct iovec iov = {m->buf, m->len};
    char ctrl[CMSG_SPACE(sizeof(int))];
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = ctrl;
    mh.msg_controllen = sizeof(ctrl);
    struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof(int));
    ssize_t n = sendmsg(g_sock, &mh, 0);
    return n == (ssize_t)m->len ? 0 : -1;
}

/* ---- event dispatch ---- */
static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static void dispatch(uint32_t id, uint16_t opcode,
                     const uint8_t *args, uint32_t len)
{
    if (id == 1 && opcode == 0) { /* wl_display.error */
        printf("WAYLAND-PROTO-ERROR object=%u code=%u\n",
               len >= 4 ? rd32(args) : 0,
               len >= 8 ? rd32(args + 4) : 0);
        fflush(stdout);
        proto_error = 1;
        return;
    }
    if (id == id_registry && opcode == 0 && len >= 12) {
        /* global(name, interface, version) */
        uint32_t name = rd32(args);
        uint32_t slen = rd32(args + 4);
        if (g_nglobals < 16 && slen > 0 && slen < 32 &&
            8 + ((slen + 3) & ~3u) + 4 <= len) {
            int i = g_nglobals++;
            g_globals[i].name = name;
            memcpy(g_globals[i].iface, args + 8, slen - 1);
            g_globals[i].iface[slen - 1] = '\0';
            g_globals[i].version =
                rd32(args + 8 + ((slen + 3) & ~3u));
        }
        return;
    }
    if (id == id_xdg && opcode == 0 && len >= 4) { /* ping */
        msg_t m;
        m_begin(&m, id_xdg, 2); /* pong */
        m_u32(&m, rd32(args));
        m_send(&m);
        return;
    }
    if (id == id_toplevel && opcode == 0 && len >= 8) {
        cfg_w = (int)rd32(args);
        cfg_h = (int)rd32(args + 4);
        return;
    }
    if (id == id_xdg_surface && opcode == 0 && len >= 4) {
        cfg_serial = rd32(args);
        have_configure = 1;
        return;
    }
    if (id == id_frame_cb && opcode == 0) {
        frame_done = 1;
        return;
    }
    if (id == id_buffer && opcode == 0) {
        buffer_released = 1;
        return;
    }
    if (id == id_keyboard && opcode == 3 && len >= 16) {
        key_code = (int)rd32(args + 8);
        return;
    }
    if (id == id_pointer)
        pointer_events++;
    /* wl_callback.done for sync: any other callback id */
    if (opcode == 0 && len == 4 && id != id_shm && id != id_seat)
        sync_done = 1;
}
/* Read events for up to timeout_ms; returns 0 if any arrived. */
static int pump(int timeout_ms)
{
    struct pollfd pfd = {g_sock, POLLIN, 0};
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0)
        return -1;
    ssize_t n = recv(g_sock, g_in + g_inlen,
                     sizeof(g_in) - g_inlen, 0);
    if (n <= 0)
        return -1;
    g_inlen += (uint32_t)n;
    uint32_t off = 0;
    while (off + 8 <= g_inlen) {
        uint32_t id = rd32(g_in + off);
        uint32_t hdr2 = rd32(g_in + off + 4);
        uint32_t size = hdr2 >> 16;
        if (size < 8 || off + size > g_inlen)
            break;
        dispatch(id, (uint16_t)hdr2, g_in + off + 8, size - 8);
        off += size;
    }
    memmove(g_in, g_in + off, g_inlen - off);
    g_inlen -= off;
    return 0;
}
static int wait_for(int *flag, int timeout_ms)
{
    int waited = 0;
    while (!*flag && !proto_error && waited < timeout_ms) {
        pump(200);
        waited += 200;
    }
    return *flag ? 0 : -1;
}
static uint32_t bind_global(const char *iface, uint32_t want_version)
{
    for (int i = 0; i < g_nglobals; i++) {
        if (strcmp(g_globals[i].iface, iface) == 0) {
            uint32_t id = new_id();
            uint32_t ver = g_globals[i].version < want_version
                               ? g_globals[i].version
                               : want_version;
            msg_t m;
            m_begin(&m, id_registry, 0); /* bind */
            m_u32(&m, g_globals[i].name);
            m_string(&m, iface);
            m_u32(&m, ver);
            m_u32(&m, id);
            if (m_send(&m) != 0)
                return 0;
            return id;
        }
    }
    return 0;
}

int main(void)
{
    musl_app_name = "musl-wayland";
    msg_t m;

    /* Generic IPC socket stack (track D): AF_INET exists now,
     * a bogus family is still honest EAFNOSUPPORT. */
    int inet = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(inet >= 0, 1);
    if (inet >= 0)
        close(inet);
    int bad = socket(99, SOCK_STREAM, 0);
    CHECK(bad < 0 && errno == EAFNOSUPPORT, 1);
    /* memfd_create name pointer is validated (EFAULT on NULL) */
    CHECK(syscall(SYS_memfd_create, NULL, 0) == -1 &&
              errno == EFAULT,
          2);
    int mfd0 = memfd_create("probe", MFD_CLOEXEC);
    CHECK(mfd0 >= 0, 2);
    if (ftruncate(mfd0, 4096) != 0)
        printf("WAYLAND-DEBUG ftruncate errno=%d\n", errno);
    CHECK(ftruncate(mfd0, 4096) == 0, 3);
    void *probe = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_SHARED, mfd0, 0);
    CHECK(probe != MAP_FAILED, 4);
    ((uint32_t *)probe)[0] = 0xdeadbeef;
    CHECK(((uint32_t *)probe)[0] == 0xdeadbeef, 5);
    CHECK(munmap(probe, 4096) == 0, 6);
    close(mfd0);
    int reg = open("/etc/motd", O_RDONLY);
    if (reg >= 0) {
        /* M16: MAP_SHARED on a regular file is real now. A read-only
         * shared mapping succeeds and sees file bytes; a writable
         * shared mapping on an O_RDONLY fd is EACCES. */
        void *p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, reg, 0);
        CHECK(p != MAP_FAILED, 7);
        CHECK(memcmp(p, "Benvenuto", 9) == 0, 7);
        CHECK(munmap(p, 4096) == 0, 7);
        void *w = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_SHARED, reg, 0);
        CHECK(w == MAP_FAILED && errno == EACCES, 7);
        close(reg);
    }

    g_sock = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(g_sock >= 0, 10);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, "/run/user/1000/wayland-0");
    int conn_rc = connect(g_sock, (struct sockaddr *)&addr,
                          sizeof(addr));
    if (conn_rc != 0)
        printf("WAYLAND-DEBUG connect errno=%d\n", errno);
    CHECK(conn_rc == 0, 11);

    id_registry = new_id();
    m_begin(&m, 1, 1); /* get_registry */
    m_u32(&m, id_registry);
    CHECK(m_send(&m) == 0, 12);
    uint32_t sync_id = new_id();
    m_begin(&m, 1, 0); /* sync */
    m_u32(&m, sync_id);
    CHECK(m_send(&m) == 0, 13);
    CHECK(wait_for(&sync_done, 5000) == 0, 14);
    CHECK(g_nglobals >= 4, 15);

    id_compositor = bind_global("wl_compositor", 4);
    id_shm = bind_global("wl_shm", 1);
    id_xdg = bind_global("xdg_wm_base", 2);
    id_seat = bind_global("wl_seat", 2);
    CHECK(id_compositor && id_shm && id_xdg && id_seat, 16);

    id_pointer = new_id();
    m_begin(&m, id_seat, 0); /* get_pointer */
    m_u32(&m, id_pointer);
    CHECK(m_send(&m) == 0, 17);
    id_keyboard = new_id();
    m_begin(&m, id_seat, 1); /* get_keyboard */
    m_u32(&m, id_keyboard);
    CHECK(m_send(&m) == 0, 18);

    id_surface = new_id();
    m_begin(&m, id_compositor, 0); /* create_surface */
    m_u32(&m, id_surface);
    CHECK(m_send(&m) == 0, 19);
    id_xdg_surface = new_id();
    m_begin(&m, id_xdg, 1); /* get_xdg_surface */
    m_u32(&m, id_xdg_surface);
    m_u32(&m, id_surface);
    CHECK(m_send(&m) == 0, 20);
    id_toplevel = new_id();
    m_begin(&m, id_xdg_surface, 1); /* get_toplevel */
    m_u32(&m, id_toplevel);
    CHECK(m_send(&m) == 0, 21);
    m_begin(&m, id_toplevel, 2); /* set_title */
    m_string(&m, "WaylandTest");
    CHECK(m_send(&m) == 0, 22);
    m_begin(&m, id_toplevel, 3); /* set_app_id */
    m_string(&m, "org.tushi.waylandtest");
    CHECK(m_send(&m) == 0, 23);
    m_begin(&m, id_surface, 6); /* initial commit */
    CHECK(m_send(&m) == 0, 24);

    CHECK(wait_for(&have_configure, 5000) == 0, 25);
    CHECK(cfg_w > 0 && cfg_h > 0, 26);
    printf("WAYLAND-CONFIGURE %dx%d serial=%u\n", cfg_w, cfg_h,
           cfg_serial);
    fflush(stdout);
    m_begin(&m, id_xdg_surface, 4); /* ack_configure */
    m_u32(&m, cfg_serial);
    CHECK(m_send(&m) == 0, 27);

    int w = cfg_w, h = cfg_h;
    int stride = w * 4;
    int pool_size = stride * h;
    int mfd = memfd_create("wl-pool", MFD_CLOEXEC);
    CHECK(mfd >= 0, 28);
    CHECK(ftruncate(mfd, pool_size) == 0, 29);
    uint32_t *px = mmap(NULL, pool_size, PROT_READ | PROT_WRITE,
                        MAP_SHARED, mfd, 0);
    CHECK(px != MAP_FAILED, 30);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t c = ((x / 32) + (y / 32)) % 2
                             ? 0xFFFF00FFu  /* magenta */
                             : 0xFF00FFFFu; /* cyan */
            if (x < 4 || y < 4 || x >= w - 4 || y >= h - 4)
                c = 0xFFFFFFFFu;
            px[y * w + x] = c;
        }

    /* Audit swarm2 G: failing sendmsg(SCM_RIGHTS, bad iov)
     * must not leak bridge shm-queue slots -- 5 failures then
     * the real create_pool send below still succeeds (queue
     * depth is 4; a leak would make it EINVAL). */
    for (int i = 0; i < 5; i++) {
        char ctrl[CMSG_SPACE(sizeof(int))];
        struct iovec biov = {(void *)0xdead0000, 16};
        struct msghdr bmh;
        memset(&bmh, 0, sizeof(bmh));
        bmh.msg_iov = &biov;
        bmh.msg_iovlen = 1;
        bmh.msg_control = ctrl;
        bmh.msg_controllen = sizeof(ctrl);
        struct cmsghdr *bc = CMSG_FIRSTHDR(&bmh);
        bc->cmsg_level = SOL_SOCKET;
        bc->cmsg_type = SCM_RIGHTS;
        bc->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(bc), &mfd, sizeof(int));
        CHECK(sendmsg(g_sock, &bmh, 0) == -1 && errno == EFAULT,
              31);
    }

    id_pool = new_id();
    m_begin(&m, id_shm, 0); /* create_pool(new_id, fd, size) */
    m_u32(&m, id_pool);
    m_u32(&m, (uint32_t)pool_size);
    CHECK(m_send_fd(&m, mfd) == 0, 31);
    id_buffer = new_id();
    m_begin(&m, id_pool, 0); /* create_buffer */
    m_u32(&m, id_buffer);
    m_u32(&m, 0);
    m_u32(&m, (uint32_t)w);
    m_u32(&m, (uint32_t)h);
    m_u32(&m, (uint32_t)stride);
    m_u32(&m, 1); /* XRGB8888 */
    CHECK(m_send(&m) == 0, 32);
    m_begin(&m, id_surface, 1); /* attach */
    m_u32(&m, id_buffer);
    m_u32(&m, 0);
    m_u32(&m, 0);
    CHECK(m_send(&m) == 0, 33);
    m_begin(&m, id_surface, 2); /* damage */
    m_u32(&m, 0); m_u32(&m, 0);
    m_u32(&m, (uint32_t)w); m_u32(&m, (uint32_t)h);
    CHECK(m_send(&m) == 0, 34);
    id_frame_cb = new_id();
    m_begin(&m, id_surface, 3); /* frame */
    m_u32(&m, id_frame_cb);
    CHECK(m_send(&m) == 0, 35);
    m_begin(&m, id_surface, 6); /* commit */
    CHECK(m_send(&m) == 0, 36);

    CHECK(wait_for(&frame_done, 5000) == 0, 37);
    CHECK(wait_for(&buffer_released, 5000) == 0, 38);
    printf("WAYLAND-CLIENT-OK %dx%d\nWAYLAND-READY\n", w, h);
    fflush(stdout);
    int waited = 0;
    while (key_code < 0 && !proto_error && waited < 30000) {
        pump(200);
        waited += 200;
    }
    CHECK(key_code >= 0, 39);
    printf("WAYLAND-INPUT-OK key=%d pointer=%d\n", key_code,
           pointer_events);
    fflush(stdout);
    /* Keep the window up briefly for the screendump assert. */
    sleep(2);

    m_begin(&m, id_toplevel, 0); /* destroy */
    m_send(&m);
    m_begin(&m, id_xdg_surface, 0);
    m_send(&m);
    m_begin(&m, id_surface, 0);
    m_send(&m);
    m_begin(&m, id_buffer, 0);
    m_send(&m);
    m_begin(&m, id_pool, 1);
    m_send(&m);
    munmap(px, pool_size);
    close(mfd);
    close(g_sock);
    printf("WAYLAND-CLIENT-DONE\n");
    fflush(stdout);
    return 39;
}
