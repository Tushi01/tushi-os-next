/* devfs (M14): the /dev character devices, as a virtual overlay
 * in the VFS (no device nodes are stored in TushiFS; creating,
 * unlinking or chmod-ing entries is EROFS, declared).
 *
 * Semantics are the real Linux ones for each device:
 *   null    read = EOF, write discards
 *   zero    read = zero bytes, write discards
 *   full    read = zero bytes, write = ENOSPC
 *   random  read = bytes from the kernel xorshift generator,
 *   urandom same generator: NOT cryptographic (declared in
 *           SECURITY.md, same source as getrandom)
 *   tty     the serial console (COM1): read/write go to the
 *           same UART ring/serial lock as fd 0/1/2. There is
 *           no termios/line discipline: TCGETS is ENOTTY and
 *           isatty() is false, declared; TIOCGWINSZ reports
 *           the serial console size like fd 0.
 * Major/minor are the Linux numbers. Perms 0666: a single-user
 * serial console with no sessions; declared, not a tty ACL. */
#ifndef TUSHI_FS_DEVFS_H
#define TUSHI_FS_DEVFS_H

#include <stdint.h>

enum devfs_id {
    DEV_NULL = 0,
    DEV_ZERO,
    DEV_FULL,
    DEV_RANDOM,
    DEV_URANDOM,
    DEV_TTY,
    DEV_COUNT
};

typedef struct {
    const char *name;
    uint32_t major, minor;
    uint32_t perms;
} devfs_entry_t;

static const devfs_entry_t devfs_table[DEV_COUNT] = {
    {"null",    1, 3, 0666},
    {"zero",    1, 5, 0666},
    {"full",    1, 7, 0666},
    {"random",  1, 8, 0666},
    {"urandom", 1, 9, 0666},
    {"tty",     5, 0, 0666},
};

static inline int devfs_lookup(const char *name, int len)
{
    for (int i = 0; i < DEV_COUNT; i++) {
        const char *n = devfs_table[i].name;
        int j = 0;
        while (n[j] && j < len && n[j] == name[j])
            j++;
        if (j == len && n[j] == '\0')
            return i;
    }
    return -1;
}

#endif
