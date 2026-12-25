/* Credentials and capabilities (M11 fase 3, ADR-010).
 *
 * Pure logic, host-testable: every process carries uid/gid plus a
 * capability mask granted explicitly at spawn by init (kernel) or
 * by a root parent. uid 0 is root and implicitly holds every
 * capability; a non-root process holds only the capabilities in
 * its mask. Capabilities are NOT inherited by ordinary spawn and
 * cannot be delegated by a non-root parent: the display server
 * (uid 1000 + CAP_DISPLAY) spawning an app must not hand the app
 * the framebuffer. Dropping uid from root to non-root clears the
 * mask and is irreversible (setuid/setgid are root-only).
 * Execve clears the mask too (process_execve commit): a spawn
 * grant never survives into a different program image. */
#ifndef TUSHI_KERNEL_CRED_H
#define TUSHI_KERNEL_CRED_H

#include <stdint.h>
#include "tushi/syscall.h" /* TUSHI_CAP_* */

#define TUSHI_UID_ROOT 0
#define TUSHI_UID_USER 1000 /* utente tushi */
#define TUSHI_GID_USER 1000
#define TUSHI_ID_MAX 65535

typedef struct {
    int uid;
    int gid;
    uint32_t caps;
} cred_t;

static inline int cred_is_root(const cred_t *c)
{
    return c->uid == TUSHI_UID_ROOT;
}

static inline int cred_has_cap(const cred_t *c, uint32_t cap)
{
    return cred_is_root(c) || (c->caps & cap) == cap;
}

static inline int cred_id_valid(int id)
{
    return id >= 0 && id <= TUSHI_ID_MAX;
}

static inline int cred_caps_valid(uint32_t caps)
{
    return (caps & ~TUSHI_CAP_ALL) == 0;
}

/* May `parent` spawn a child with credentials `child`?
 * Root parent: any valid uid/gid, any known capabilities.
 * Non-root parent: child must keep the parent's uid/gid and get
 * NO capabilities (capabilities are granted by init/root only,
 * never delegated sideways or down by an unprivileged process). */
static inline int cred_spawn_allowed(const cred_t *parent,
                                     const cred_t *child)
{
    if (!cred_id_valid(child->uid) || !cred_id_valid(child->gid) ||
        !cred_caps_valid(child->caps))
        return 0;
    if (cred_is_root(parent))
        return 1;
    return child->uid == parent->uid && child->gid == parent->gid &&
           child->caps == 0;
}

/* POSIX-style permission check: root bypasses; owner bits when
 * uid matches, else group bits when gid matches, else other bits.
 * need is an rwx mask (4/2/1). */
static inline int cred_perm_ok(const cred_t *c, uint32_t perms,
                               uint32_t owner_uid, uint32_t owner_gid,
                               uint32_t need)
{
    if (cred_is_root(c))
        return 1;
    uint32_t bits;
    if ((uint32_t)c->uid == owner_uid)
        bits = (perms >> 6) & 7u;
    else if ((uint32_t)c->gid == owner_gid)
        bits = (perms >> 3) & 7u;
    else
        bits = perms & 7u;
    return (bits & need) == need;
}

#endif
