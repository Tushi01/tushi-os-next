/* Pure sockaddr parsing/formatting for the Linux socket layer
 * (extracted audit swarm2 G so host fuzzing exercises the exact
 * kernel logic under ASan: tests/host/test_fuzz.c). No kernel
 * state: bytes in, parsed struct out. Errors are negative Linux
 * errno values (EINVAL 22, ENAMETOOLONG 36, EAFNOSUPPORT 97),
 * matching kernel/ipc_sock.h LX_*. Unix paths arrive absolutised
 * (or abstract) from syscall.c. */
#ifndef TUSHI_KERNEL_IPC_ADDR_H
#define TUSHI_KERNEL_IPC_ADDR_H

#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define IPC_PATH_KEY_MAX 108 /* sockaddr_un sun_path */
#define IPC_AF_UNIX 1
#define IPC_AF_INET 2

typedef struct {
    int family;
    char path[IPC_PATH_KEY_MAX]; /* unix key (abstract: name) */
    int abstract;
    uint32_t ip;   /* inet host order */
    uint16_t port; /* inet host order */
} ipc_sockaddr_t;

static inline int ipc_key_eq(const char *a, const char *b)
{
    int i = 0;
    while (a[i] && a[i] == b[i])
        i++;
    return a[i] == b[i];
}

static inline void ipc_key_copy(char *dst, const char *src)
{
    int i = 0;
    for (; i < IPC_PATH_KEY_MAX - 1 && src[i]; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

static inline int64_t ipc_parse_addr(const uint8_t *addr,
                                     uint32_t addrlen,
                                     ipc_sockaddr_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!addr || addrlen < 2)
        return -22; /* EINVAL */
    out->family = addr[0] | (addr[1] << 8);
    if (out->family == IPC_AF_UNIX) {
        if (addrlen < 3)
            return -22; /* unnamed: not bindable/connectable */
        uint32_t n = addrlen - 2;
        /* sizeof(struct sockaddr_un) is a legal addrlen: the
         * path is NUL-terminated inside sun_path[108], padding
         * after the NUL is ignored like Linux. */
        if (n > IPC_PATH_KEY_MAX)
            return -36; /* ENAMETOOLONG */
        if (addr[2] == 0) {
            out->abstract = 1;
            /* abstract name: bytes after the leading NUL, may
             * contain anything except we store it NUL-terminated;
             * embedded NULs truncate the key (declared). */
            uint32_t i = 0;
            for (; i + 1 < n && i < IPC_PATH_KEY_MAX - 1 &&
                   addr[3 + i]; i++)
                out->path[i] = (char)addr[3 + i];
            out->path[i] = '\0';
            if (i == 0)
                return -22;
            if (i == IPC_PATH_KEY_MAX - 1 && i + 1 < n &&
                addr[3 + i])
                return -36;
        } else {
            uint32_t i = 0;
            for (; i < n && i < IPC_PATH_KEY_MAX - 1 &&
                   addr[2 + i]; i++)
                out->path[i] = (char)addr[2 + i];
            out->path[i] = '\0';
            if (i == 0)
                return -22;
            if (i == IPC_PATH_KEY_MAX - 1 && i < n && addr[2 + i])
                return -36;
        }
        return 0;
    }
    if (out->family == IPC_AF_INET) {
        if (addrlen < 16)
            return -22;
        out->port = (uint16_t)((addr[2] << 8) | addr[3]);
        out->ip = ((uint32_t)addr[4] << 24) |
                  ((uint32_t)addr[5] << 16) |
                  ((uint32_t)addr[6] << 8) | addr[7];
        return 0;
    }
    return -97; /* EAFNOSUPPORT */
}

static inline uint32_t ipc_format_addr(const ipc_sockaddr_t *a,
                                       uint8_t *out, uint32_t cap)
{
    uint8_t buf[2 + IPC_PATH_KEY_MAX];
    uint32_t len;
    memset(buf, 0, sizeof(buf));
    buf[0] = (uint8_t)a->family;
    buf[1] = (uint8_t)(a->family >> 8);
    if (a->family == IPC_AF_UNIX) {
        uint32_t i = 0;
        if (a->abstract) {
            buf[2] = 0;
            while (a->path[i] && i < IPC_PATH_KEY_MAX - 2) {
                buf[3 + i] = (uint8_t)a->path[i];
                i++;
            }
            len = 3 + i;
        } else {
            while (a->path[i] && i < IPC_PATH_KEY_MAX - 1) {
                buf[2 + i] = (uint8_t)a->path[i];
                i++;
            }
            len = 2 + i + (a->path[0] ? 1 : 0);
        }
    } else {
        buf[2] = (uint8_t)(a->port >> 8);
        buf[3] = (uint8_t)a->port;
        buf[4] = (uint8_t)(a->ip >> 24);
        buf[5] = (uint8_t)(a->ip >> 16);
        buf[6] = (uint8_t)(a->ip >> 8);
        buf[7] = (uint8_t)a->ip;
        len = 16;
    }
    if (out && cap) {
        uint32_t n = len < cap ? len : cap;
        memcpy(out, buf, n);
    }
    return len;
}

#endif
