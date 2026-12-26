/* procfs (M14): the /proc virtual overlay in the VFS. Every
 * value comes from live kernel state (task table, PIT ticks,
 * PMM frame counts, CPUID via hwinfo); nothing is invented.
 * Declared gaps: no starttime (not tracked, reported 0), no
 * page cache (Buffers/Cached are truly 0), MemAvailable ==
 * MemFree (no reclaimable cache exists), content is a
 * snapshot taken at open() (Linux regenerates per read).
 *
 * Layout:
 *   /proc                 dir: pid dirs, self, global files
 *   /proc/self            symlink to the caller's tgid
 *   /proc/<pid>           dir (live tasks only, incl. kernel)
 *   /proc/<pid>/cmdline   argv NUL-joined as loaded
 *   /proc/<pid>/stat      Linux field order, real values
 *   /proc/<pid>/status    Name/State/Pid/PPid/Uid/Gid/Threads/VmRSS
 *   /proc/meminfo cpuinfo uptime version mounts
 * Read-only: writes/creates/unlinks are EROFS/EACCES. */
#ifndef TUSHI_FS_PROCFS_H
#define TUSHI_FS_PROCFS_H

#include <stdint.h>
#include "sched.h"
#include "tushi/syscall.h"

enum procfs_kind {
    PROC_ROOT = 0,   /* /proc */
    PROC_SELF,       /* /proc/self (symlink) */
    PROC_PIDDIR,     /* /proc/<pid> */
    PROC_PIDFILE,    /* /proc/<pid>/<file> */
    PROC_GLOBAL      /* /proc/<global file> */
};
enum procfs_file {
    PROC_F_CMDLINE = 0,
    PROC_F_STAT,
    PROC_F_STATUS,
    PROC_F_MEMINFO,
    PROC_F_CPUINFO,
    PROC_F_UPTIME,
    PROC_F_VERSION,
    PROC_F_MOUNTS
};

typedef struct {
    int kind; /* enum procfs_kind */
    int pid;  /* for PIDDIR/PIDFILE (self already resolved
                 only in stat/content, parse keeps SELF) */
    int file; /* enum procfs_file for PIDFILE/GLOBAL */
} procfs_ref_t;

/* Parse an absolute path known to start with "/proc".
 * Returns 0 and fills ref, or negative TUSHI_E* (ENOENT for
 * unknown names/dead pids, ENOTDIR below a file). `caller`
 * resolves /proc/self. No locking: task table reads tolerate
 * concurrent state changes (single values, revalidated). */
int procfs_parse(task_t *caller, const char *path, procfs_ref_t *ref);

/* Fill stat for a parsed ref. root_read_only only affects the
 * mounts content, not stat. Size is the generated content
 * length for files (computed), 0 for dirs. */
void procfs_stat(task_t *caller, const procfs_ref_t *ref,
                 tushi_stat_t *out);

/* Generate file content into buf (cap bytes). Returns length
 * written (<= cap) or negative TUSHI_E* when the pid died.
 * root_read_only: for /proc/mounts rw/ro of the root fs. */
int procfs_content(task_t *caller, const procfs_ref_t *ref,
                   int root_read_only, char *buf, int cap);

/* List a proc directory (ROOT or PIDDIR): cb per entry with
 * TUSHI_TYPE_*; cb nonzero stops and is returned. */
int procfs_list(task_t *caller, const procfs_ref_t *ref,
                int (*cb)(void *ctx, const char *name, int type),
                void *ctx);

#endif
