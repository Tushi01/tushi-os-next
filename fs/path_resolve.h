/* Pure lexical path resolution (M12): join base (absolute,
 * normalized, or "" for root) with path (absolute or relative),
 * collapsing "." and ".." (clamped at root) and duplicate
 * slashes. No filesystem access: existence/permission checks are
 * the caller's job, so a ".." that lexically escapes a directory
 * the caller cannot execute still fails in the VFS ancestor
 * check. Header-only so host tests exercise the exact kernel
 * logic. Returns 0, -1 invalid (empty path), -2 too long. */
#ifndef TUSHI_FS_PATH_RESOLVE_H
#define TUSHI_FS_PATH_RESOLVE_H

static inline int tushi_path_resolve(const char *base,
                                     const char *path,
                                     char *out, int cap)
{
    if (!path || !path[0] || cap < 2)
        return -1;
    int len = 0;
    out[0] = '/';
    out[1] = '\0';
    len = 1;
    /* Feed base components first when path is relative. */
    const char *srcs[2];
    int nsrc = 0;
    if (path[0] != '/' && base && base[0])
        srcs[nsrc++] = base;
    srcs[nsrc++] = path;
    for (int s = 0; s < nsrc; s++) {
        const char *p = srcs[s];
        while (*p) {
            while (*p == '/')
                p++;
            if (!*p)
                break;
            const char *start = p;
            while (*p && *p != '/')
                p++;
            int clen = (int)(p - start);
            if (clen == 1 && start[0] == '.')
                continue;
            if (clen == 2 && start[0] == '.' && start[1] == '.') {
                if (len > 1) {
                    int i = len - 1;
                    while (i > 0 && out[i] != '/')
                        i--;
                    len = i == 0 ? 1 : i;
                    out[len] = '\0';
                }
                continue;
            }
            int need = len + (len > 1 ? 1 : 0) + clen;
            if (need >= cap)
                return -2;
            if (len > 1)
                out[len++] = '/';
            for (int i = 0; i < clen; i++)
                out[len++] = start[i];
            out[len] = '\0';
        }
    }
    return 0;
}

#endif
