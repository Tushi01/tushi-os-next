/* Pure /proc path syntax (extracted audit swarm2 G so host
 * fuzzing exercises the exact kernel logic under ASan:
 * tests/host/test_fuzz.c). No task-table access: the caller
 * (fs/procfs.c procfs_parse) validates that a PIDDIR/PIDFILE
 * pid is a live task. Errors are negative TUSHI_E* values
 * (ENOENT 5, ENOTDIR 10 from tushi/syscall.h). Kind/file enums
 * mirror fs/procfs.h (kept numeric here to stay header-pure). */
#ifndef TUSHI_FS_PROCFS_PARSE_H
#define TUSHI_FS_PROCFS_PARSE_H

enum {
    PROCFS_K_ROOT = 0,
    PROCFS_K_SELF,
    PROCFS_K_PIDDIR,
    PROCFS_K_PIDFILE,
    PROCFS_K_GLOBAL
};
enum {
    PROCFS_F_CMDLINE = 0,
    PROCFS_F_STAT,
    PROCFS_F_STATUS,
    PROCFS_F_MEMINFO,
    PROCFS_F_CPUINFO,
    PROCFS_F_UPTIME,
    PROCFS_F_VERSION,
    PROCFS_F_MOUNTS
};

typedef struct {
    int kind;
    int pid;
    int file;
} procfs_syntax_t;

static const char *const procfs_global_names[] = {
    "meminfo", "cpuinfo", "uptime", "version", "mounts"
};
static const int procfs_global_files[] = {
    PROCFS_F_MEMINFO, PROCFS_F_CPUINFO, PROCFS_F_UPTIME,
    PROCFS_F_VERSION, PROCFS_F_MOUNTS
};
static const char *const procfs_pid_names[] = {
    "cmdline", "stat", "status"
};
static const int procfs_pid_files[] = {
    PROCFS_F_CMDLINE, PROCFS_F_STAT, PROCFS_F_STATUS
};

static inline int procfs_streq_n(const char *a, const char *b,
                                 int len)
{
    int i = 0;
    while (i < len && a[i] && a[i] == b[i])
        i++;
    return i == len && a[i] == '\0';
}

/* Component [start, start+len) of path; returns next offset. */
static inline int procfs_comp(const char *path, int pos,
                              int *start, int *len)
{
    if (path[pos] == '/')
        pos++;
    *start = pos;
    while (path[pos] && path[pos] != '/')
        pos++;
    *len = pos - *start;
    return pos;
}

/* path is "/proc" or "/proc/..." (VFS checked the prefix).
 * self_pid resolves /proc/self[/...]. */
static inline int procfs_parse_syntax(const char *path, int self_pid,
                                      procfs_syntax_t *ref)
{
    ref->kind = PROCFS_K_ROOT;
    ref->pid = 0;
    ref->file = -1;
    if (path[5] == '\0')
        return 0;
    int start, len;
    int pos = procfs_comp(path, 5, &start, &len);
    const char *c = path + start;
    int pid = -1;
    if (procfs_streq_n("self", c, len)) {
        if (path[pos] == '\0') {
            ref->kind = PROCFS_K_SELF;
            ref->pid = self_pid;
            return 0;
        }
        pid = self_pid;
    } else {
        long v = 0;
        int numeric = len > 0;
        for (int i = 0; i < len; i++) {
            if (c[i] < '0' || c[i] > '9') {
                numeric = 0;
                break;
            }
            v = v * 10 + (c[i] - '0');
            if (v > 0x7fffffffL)
                numeric = 0;
        }
        if (numeric) {
            pid = (int)v;
        } else {
            for (unsigned i = 0;
                 i < sizeof(procfs_global_names) /
                         sizeof(procfs_global_names[0]);
                 i++) {
                if (procfs_streq_n(procfs_global_names[i], c,
                                   len)) {
                    if (path[pos] != '\0')
                        return -10; /* TUSHI_ENOTDIR */
                    ref->kind = PROCFS_K_GLOBAL;
                    ref->file = procfs_global_files[i];
                    return 0;
                }
            }
            return -5; /* TUSHI_ENOENT */
        }
    }
    if (pid <= 0)
        return -5;
    ref->pid = pid;
    if (path[pos] == '\0') {
        ref->kind = PROCFS_K_PIDDIR;
        return 0;
    }
    pos = procfs_comp(path, pos, &start, &len);
    c = path + start;
    for (unsigned i = 0;
         i < sizeof(procfs_pid_names) /
                 sizeof(procfs_pid_names[0]);
         i++) {
        if (procfs_streq_n(procfs_pid_names[i], c, len)) {
            if (path[pos] != '\0')
                return -10;
            ref->kind = PROCFS_K_PIDFILE;
            ref->file = procfs_pid_files[i];
            return 0;
        }
    }
    return -5;
}

#endif
