/* Linux IPC + socket objects (swarm track D): epoll, eventfd,
 * timerfd, signalfd and sockets (AF_UNIX stream/dgram, AF_INET
 * TCP/UDP loopback + UDP via the M9 stack). Objects live in a
 * refcounted table and are referenced from fd slots by a negative
 * encoding disjoint from console (-100..-102) and pipes
 * (-1000..-1063): FD_IPC_BASE - index.
 *
 * All functions here return negative LINUX errno values (the
 * socket syscall surface needs ECONNREFUSED & friends, which the
 * native TUSHI_E* set does not have); compat.c translates the
 * read/write subset back to TUSHI_E* for the fd routing layer.
 * Declared limits live in docs/LINUX_SYSCALL_STATUS.md. */
#ifndef TUSHI_KERNEL_IPC_SOCK_H
#define TUSHI_KERNEL_IPC_SOCK_H

#include <stdint.h>
#include "sched.h"

#define FD_IPC_BASE (-10000)
#define FD_IPC_MAX 32
#define FD_IS_IPC(v) ((v) <= FD_IPC_BASE && (v) > FD_IPC_BASE - FD_IPC_MAX)
#define FD_IPC_IDX(v) (FD_IPC_BASE - (v))
#define FD_IPC_ENCODE(idx) (FD_IPC_BASE - (idx))

/* Linux errno values used by this module. */
#define LX_EPERM 1
#define LX_ENOENT 2
#define LX_EINTR 4
#define LX_EIO 5
#define LX_EBADF 9
#define LX_EAGAIN 11
#define LX_ENOMEM 12
#define LX_EACCES 13
#define LX_EFAULT 14
#define LX_EBUSY 16
#define LX_EEXIST 17
#define LX_ENODEV 19
#define LX_ENOTDIR 20
#define LX_EISDIR 21
#define LX_EINVAL 22
#define LX_EMFILE 24
#define LX_EPIPE 32
#define LX_ENAMETOOLONG 36
#define LX_ENOSYS 38
#define LX_ENOPROTOOPT 92
#define LX_EPROTONOSUPPORT 93
#define LX_EOPNOTSUPP 95
#define LX_EAFNOSUPPORT 97
#define LX_EADDRINUSE 98
#define LX_EADDRNOTAVAIL 99
#define LX_ENETUNREACH 101
#define LX_ECONNABORTED 103
#define LX_ECONNRESET 104
#define LX_ENOBUFS 105
#define LX_EISCONN 106
#define LX_ENOTCONN 107
#define LX_ETIMEDOUT 110
#define LX_ECONNREFUSED 111
#define LX_EHOSTUNREACH 113
#define LX_EALREADY 114
#define LX_EINPROGRESS 115
#define LX_EPROTOTYPE 91
#define LX_EMSGSIZE 90
#define LX_EDESTADDRREQ 89

/* Refcount hooks for the fd layer (fd_pin/fd_unpin/dup/fork). */
void ipc_ref(int encoded);
void ipc_unref(int encoded);
/* 1 when the encoded object is a socket (fstat mode), else 0. */
int ipc_is_socket(int encoded);
/* Generation of the object behind encoded, 0 when gone. Epoll
 * entries snapshot it so a closed+reused slot never aliases. */
uint32_t ipc_generation(int encoded);
/* Data generation for epoll edge-triggering: changes when new
 * readable data lands on the object. */
uint32_t ipc_data_gen(int encoded);

/* fd-object behaviour routed from compat.c. flags = FD_FLAG_*.
 * Return bytes or negative Linux errno. */
int64_t ipc_read(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len);
int64_t ipc_write(task_t *t, int encoded, int fd_flags,
                  uint64_t user_buf, uint64_t len);
/* POLL* bits for poll/ppoll/select/epoll. */
int ipc_poll(task_t *t, int encoded, int events);
/* Bytes readable without blocking (FIONREAD), -1 unknown. */
int64_t ipc_readable(task_t *t, int encoded);

/* Constructors: install a fresh object in t's fd table.
 * fd_flags = FD_FLAG_* (NONBLOCK/CLOEXEC). Return fd or -errno. */
int64_t ipc_eventfd_create(task_t *t, uint64_t initval, int semaphore,
                           int fd_flags);
int64_t ipc_timerfd_create(task_t *t, int clockid, int fd_flags);
int64_t ipc_signalfd_create(task_t *t, uint64_t mask, int fd_flags);
/* Replace the mask of an existing signalfd (signalfd(fd,...)). */
int64_t ipc_signalfd_setmask(int encoded, uint64_t mask);
int64_t ipc_epoll_create(task_t *t, int fd_flags);

/* timerfd_settime/gettime. Times are nanoseconds; it_value 0
 * disarms. abstime: value is absolute on the timer's clock.
 * realtime_now_ns is CLOCK_REALTIME now (from the RTC) so this
 * module stays free of RTC code. gettime fills remaining/interval
 * ns (0/0 when disarmed). */
int64_t ipc_timerfd_settime(int encoded, int abstime,
                            uint64_t value_ns, uint64_t interval_ns,
                            uint64_t realtime_now_ns,
                            uint64_t *old_value_ns,
                            uint64_t *old_interval_ns);
int64_t ipc_timerfd_gettime(int encoded, uint64_t realtime_now_ns,
                            uint64_t *value_ns, uint64_t *interval_ns);

/* Epoll. ctl op: 1 ADD, 2 DEL, 3 MOD (Linux EPOLL_CTL_*).
 * target_fd/target_encoded snapshot the watched object; the
 * caller (syscall.c) pinned it. wait fills up to maxevents
 * packed 12-byte epoll_event records in a kernel buffer and
 * returns the count; readiness is re-checked through the
 * caller's fd table (entry fd number + encoded snapshot), so
 * wait needs the task. timeout_ms < 0 waits forever. */
int64_t ipc_epoll_ctl(task_t *t, int ep_encoded, int op,
                      int target_fd, int target_encoded,
                      uint32_t events, uint64_t data);
int64_t ipc_epoll_wait(task_t *t, int ep_encoded, uint8_t *out,
                       int maxevents, int64_t timeout_ms);

/* Sockets. domain/type/protocol are Linux values; type may carry
 * SOCK_NONBLOCK (04000) / SOCK_CLOEXEC (02000000) which the
 * caller strips into fd_flags. Addresses are kernel copies of
 * struct sockaddr (unix path already absolutised by syscall.c,
 * abstract names keep their leading NUL). addr_out/addrlen_out
 * receive the peer/local address on success when non-NULL;
 * addr_cap bounds addr_out. */
int64_t ipc_socket_create(task_t *t, int domain, int type,
                          int protocol, int fd_flags);
int64_t ipc_socketpair(task_t *t, int domain, int type,
                       int protocol, int fd_flags, int fds_out[2]);
int64_t ipc_bind(task_t *t, int encoded, const uint8_t *addr,
                 uint32_t addrlen);
int64_t ipc_listen(task_t *t, int encoded, int backlog);
int64_t ipc_connect(task_t *t, int encoded, int fd_flags,
                    const uint8_t *addr, uint32_t addrlen);
int64_t ipc_accept(task_t *t, int encoded, int fd_flags,
                   int accept_flags, uint8_t *addr_out,
                   uint32_t addr_cap, uint32_t *addrlen_out);
int64_t ipc_shutdown(task_t *t, int encoded, int how);
/* send/recv with optional destination/source address. msg_flags
 * is Linux MSG_*; only DONTWAIT/PEEK/WAITALL/NOSIGNAL/TRUNC are
 * supported, anything else is EINVAL (declared). */
int64_t ipc_send(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len, int msg_flags,
                 const uint8_t *addr, uint32_t addrlen);
int64_t ipc_recv(task_t *t, int encoded, int fd_flags,
                 uint64_t user_buf, uint64_t len, int msg_flags,
                 uint8_t *addr_out, uint32_t addr_cap,
                 uint32_t *addrlen_out);
/* Kernel-buffer variants for sendmsg/recvmsg gather/scatter. */
int64_t ipc_send_kernel(task_t *t, int encoded, int fd_flags,
                        const uint8_t *kbuf, uint64_t len,
                        int msg_flags, const uint8_t *addr,
                        uint32_t addrlen);
int64_t ipc_recv_kernel(task_t *t, int encoded, int fd_flags,
                        uint8_t *kbuf, uint64_t len, int msg_flags,
                        uint8_t *addr_out, uint32_t addr_cap,
                        uint32_t *addrlen_out);
int64_t ipc_getsockname(task_t *t, int encoded, uint8_t *addr_out,
                        uint32_t addr_cap, uint32_t *addrlen_out);
int64_t ipc_getpeername(task_t *t, int encoded, uint8_t *addr_out,
                        uint32_t addr_cap, uint32_t *addrlen_out);
/* level/optname Linux; optval is a kernel copy. getsockopt
 * writes into optval and updates *optlen. */
int64_t ipc_setsockopt(task_t *t, int encoded, int level,
                       int optname, const uint8_t *optval,
                       uint32_t optlen);
int64_t ipc_getsockopt(task_t *t, int encoded, int level,
                       int optname, uint8_t *optval,
                       uint32_t *optlen);

/* Kernel-owned stream endpoints (Wayland display bridge): the
 * same socket objects as above, held by the kernel instead of an
 * fd slot. listen() binds+listens a real AF_UNIX path (VFS socket
 * file created as task t, the display server) and returns the
 * encoded listener (<= FD_IPC_BASE; errors are -errno above
 * it); accept() is nonblocking (-LX_EAGAIN when the
 * queue is empty) and returns the encoded server endpoint.
 * send/recv are nonblocking stream ops on an encoded endpoint:
 * send is all-or-nothing (-LX_EAGAIN when the peer ring cannot
 * take the whole buffer,
 * -LX_EPIPE when the peer is gone), recv returns >0 bytes, 0 on
 * EOF, -LX_EAGAIN when empty. close() drops the kernel reference
 * (peer sees EOF). peer_owner reports the creating task of the
 * peer socket (tgid/proc snapshot at socket_create); peer_encoded
 * is the peer object's encoding or 0. */
int64_t ipc_kernel_unix_listen(task_t *t, const char *path,
                               int backlog);
int64_t ipc_kernel_accept(int listener_encoded);
int64_t ipc_kernel_send(int encoded, const uint8_t *buf,
                        uint64_t len);
int64_t ipc_kernel_recv(int encoded, uint8_t *buf, uint64_t len);
void ipc_kernel_close(int encoded);
int ipc_peer_owner(int encoded, int *tgid, void **proc);
int ipc_peer_encoded(int encoded);

#endif
