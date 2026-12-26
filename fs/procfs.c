/* procfs implementation (M14). See procfs.h for the layout and
 * the declared gaps. All values are read from live kernel
 * state at open()/stat() time. */
#include <stddef.h>
#include "procfs.h"
#include "kernel.h"
#include "process.h"
#include "hwinfo.h"
#include "pit.h"

#define PROC_INO_BASE 0x70000000u

static int streq_n(const char *a, const char *b, int len)
{
    int i = 0;
    while (i < len && a[i] && a[i] == b[i])
        i++;
    return i == len && a[i] == '\0';
}

/* Component [start, start+len) of path; returns next offset. */
static int comp(const char *path, int pos, int *start, int *len)
{
    if (path[pos] == '/')
        pos++;
    *start = pos;
    while (path[pos] && path[pos] != '/')
        pos++;
    *len = pos - *start;
    return pos;
}

static const char *const global_names[] = {
    "meminfo", "cpuinfo", "uptime", "version", "mounts"
};
static const int global_files[] = {
    PROC_F_MEMINFO, PROC_F_CPUINFO, PROC_F_UPTIME,
    PROC_F_VERSION, PROC_F_MOUNTS
};
static const char *const pid_names[] = {"cmdline", "stat", "status"};
static const int pid_files[] = {
    PROC_F_CMDLINE, PROC_F_STAT, PROC_F_STATUS
};

int procfs_parse(task_t *caller, const char *path, procfs_ref_t *ref)
{
    /* path is "/proc" or "/proc/..." (VFS checked the prefix). */
    ref->kind = PROC_ROOT;
    ref->pid = 0;
    ref->file = -1;
    if (path[5] == '\0')
        return 0;
    int start, len;
    int pos = comp(path, 5, &start, &len);
    const char *c = path + start;
    int pid = -1;
    if (streq_n("self", c, len)) {
        if (path[pos] == '\0') {
            ref->kind = PROC_SELF;
            ref->pid = caller ? caller->id : 0;
            return 0;
        }
        pid = caller ? caller->id : 0;
    } else {
        /* numeric pid component */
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
                 i < sizeof(global_names) / sizeof(global_names[0]);
                 i++) {
                if (streq_n(global_names[i], c, len)) {
                    if (path[pos] != '\0')
                        return -TUSHI_ENOTDIR;
                    ref->kind = PROC_GLOBAL;
                    ref->file = global_files[i];
                    return 0;
                }
            }
            return -TUSHI_ENOENT;
        }
    }
    if (pid <= 0 || !task_by_pid(pid))
        return -TUSHI_ENOENT;
    ref->pid = pid;
    if (path[pos] == '\0') {
        ref->kind = PROC_PIDDIR;
        return 0;
    }
    pos = comp(path, pos, &start, &len);
    c = path + start;
    for (unsigned i = 0; i < sizeof(pid_names) / sizeof(pid_names[0]);
         i++) {
        if (streq_n(pid_names[i], c, len)) {
            if (path[pos] != '\0')
                return -TUSHI_ENOTDIR;
            ref->kind = PROC_PIDFILE;
            ref->file = pid_files[i];
            return 0;
        }
    }
    return -TUSHI_ENOENT;
}

/* ---- content formatting (bounded append) ---- */
typedef struct {
    char *buf;
    int cap;
    int len;
} out_t;
static void o_ch(out_t *o, char c)
{
    if (o->len < o->cap)
        o->buf[o->len] = c;
    o->len++;
}
static void o_str(out_t *o, const char *s)
{
    while (*s)
        o_ch(o, *s++);
}
static void o_u64(out_t *o, uint64_t v)
{
    char tmp[24];
    int n = 0;
    if (v == 0)
        tmp[n++] = '0';
    while (v) {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (n)
        o_ch(o, tmp[--n]);
}
static void o_i64(out_t *o, int64_t v)
{
    if (v < 0) {
        o_ch(o, '-');
        o_u64(o, (uint64_t)(-v));
    } else {
        o_u64(o, (uint64_t)v);
    }
}
/* seconds.centiseconds from 100 Hz ticks */
static void o_ticks(out_t *o, uint64_t ticks)
{
    o_u64(o, ticks / 100);
    o_ch(o, '.');
    uint64_t cs = ticks % 100;
    o_ch(o, (char)('0' + cs / 10));
    o_ch(o, (char)('0' + cs % 10));
}

static char state_char(const task_t *t)
{
    if (t->stopped)
        return 'T'; /* job-control stop (M16) */
    switch (t->state) {
    case TASK_RUNNING: return 'R';
    case TASK_RUNNABLE: return 'R';
    case TASK_SLEEPING: return 'S';
    case TASK_BLOCKED: return 'D'; /* uninterruptible-ish wait */
    case TASK_ZOMBIE: return 'Z';
    case TASK_REAPING: return 'Z';
    default: return '?';
    }
}
static const char *state_word(const task_t *t)
{
    if (t->stopped)
        return "T (stopped)";
    switch (t->state) {
    case TASK_RUNNING: return "R (running)";
    case TASK_RUNNABLE: return "R (runnable)";
    case TASK_SLEEPING: return "S (sleeping)";
    case TASK_BLOCKED: return "D (blocked)";
    case TASK_ZOMBIE: return "Z (zombie)";
    case TASK_REAPING: return "Z (reaping)";
    default: return "? (unknown)";
    }
}

static int thread_count(const task_t *t)
{
    int n = 0;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *o = task_by_index(i);
        if (o && o->is_user && t->is_user && o->proc == t->proc)
            n++;
    }
    return n ? n : 1;
}

/* comm is user-settable (prctl PR_SET_NAME): neutralise the
 * stat field delimiters and control bytes so /proc/<pid>/stat
 * and status stay parseable (audit swarm2 G). */
static void o_comm(out_t *o, const char *s)
{
    for (int i = 0; s[i]; i++) {
        char c = s[i];
        if (c == '(' || c == ')' || (uint8_t)c < 0x20 ||
            (uint8_t)c == 0x7f)
            c = '?';
        o_ch(o, c);
    }
}
static void content_pidfile(task_t *t, int file, out_t *o)
{
    process_t *p = t->is_user ? (process_t *)t->proc : NULL;
    if (file == PROC_F_CMDLINE) {
        if (p && p->cmdline_len) {
            for (uint32_t i = 0; i < p->cmdline_len; i++)
                o_ch(o, p->cmdline[i]);
        } else {
            /* Kernel task: no argv exists; Linux shows the
             * bracketed name for kernel threads in ps, cmdline
             * is empty. Empty is the honest content. */
        }
        return;
    }
    if (file == PROC_F_STAT) {
        /* Linux field order. Real: pid comm state ppid pgrp
         * session (M16), utime (cpu_ticks at USER_HZ=100),
         * num_threads, vsize/rss from owned frames. Declared
         * zeros: tty_nr/tpgid (console fg group is kernel
         * state, not per-process), stime (kernel time not
         * split), starttime (not tracked), priority/nice
         * mapped from scheduler priority. */
        o_i64(o, t->id);
        o_str(o, " (");
        o_comm(o, t->name);
        o_str(o, ") ");
        o_ch(o, state_char(t));
        o_ch(o, ' ');
        o_i64(o, t->parent_pid);
        o_ch(o, ' ');
        o_i64(o, t->pgid);
        o_ch(o, ' ');
        o_i64(o, t->sid);
        o_str(o, " 0 0 0 0 0 0 0 0 ");
        o_u64(o, t->cpu_ticks); /* utime */
        o_str(o, " 0 ");        /* stime: not split, declared */
        o_u64(o, t->children_cpu_ticks); /* cutime */
        o_str(o, " 0 ");        /* cstime */
        o_i64(o, 20 - t->priority * 10); /* priority-ish */
        o_str(o, " 0 ");
        o_i64(o, thread_count(t));
        o_str(o, " 0 0 ");      /* itrealvalue, starttime */
        uint64_t frames = p ? (uint64_t)p->frame_count : 0;
        o_u64(o, frames * 4096); /* vsize: owned frames only */
        o_ch(o, ' ');
        o_u64(o, frames);        /* rss in pages */
        o_ch(o, '\n');
        return;
    }
    /* status */
    o_str(o, "Name:\t");
    o_comm(o, t->name);
    o_str(o, "\nState:\t");
    o_str(o, state_word(t));
    o_str(o, "\nPid:\t");
    o_i64(o, t->id);
    o_str(o, "\nPPid:\t");
    o_i64(o, t->parent_pid);
    o_str(o, "\nUid:\t");
    o_i64(o, t->uid);
    o_ch(o, '\t');
    o_i64(o, t->uid);
    o_ch(o, '\t');
    o_i64(o, t->uid);
    o_ch(o, '\t');
    o_i64(o, t->uid);
    o_str(o, "\nGid:\t");
    o_i64(o, t->gid);
    o_ch(o, '\t');
    o_i64(o, t->gid);
    o_ch(o, '\t');
    o_i64(o, t->gid);
    o_ch(o, '\t');
    o_i64(o, t->gid);
    o_str(o, "\nThreads:\t");
    o_i64(o, thread_count(t));
    if (p) {
        o_str(o, "\nVmRSS:\t");
        o_u64(o, (uint64_t)p->frame_count * 4);
        o_str(o, " kB");
    }
    o_ch(o, '\n');
}

int procfs_content(task_t *caller, const procfs_ref_t *ref,
                   int root_read_only, char *buf, int cap)
{
    (void)caller;
    out_t o = {buf, cap, 0};
    if (ref->kind == PROC_PIDFILE) {
        task_t *t = task_by_pid(ref->pid);
        if (!t)
            return -TUSHI_ENOENT;
        content_pidfile(t, ref->file, &o);
        return o.len < cap ? o.len : cap;
    }
    if (ref->kind != PROC_GLOBAL)
        return -TUSHI_EISDIR;
    switch (ref->file) {
    case PROC_F_MEMINFO: {
        uint64_t total_kb = g_ram_mib_pub * 1024;
        uint64_t free_kb = frames_free_count() * 4;
        o_str(&o, "MemTotal:       ");
        o_u64(&o, total_kb);
        o_str(&o, " kB\nMemFree:        ");
        o_u64(&o, free_kb);
        /* No page cache exists: available == free, buffers and
         * cached are truly zero, no swap device exists. */
        o_str(&o, " kB\nMemAvailable:   ");
        o_u64(&o, free_kb);
        o_str(&o, " kB\nBuffers:        0 kB\nCached:         "
                  "0 kB\nSwapTotal:      0 kB\nSwapFree:       "
                  "0 kB\n");
        break;
    }
    case PROC_F_CPUINFO: {
        static tushi_hwinfo_t hw; /* hwinfo_fill is not cheap */
        hwinfo_fill(&hw);
        uint32_t n = hw.cpus_online ? hw.cpus_online : 1;
        for (uint32_t i = 0; i < n; i++) {
            o_str(&o, "processor\t: ");
            o_u64(&o, i);
            o_str(&o, "\nvendor_id\t: ");
            o_str(&o, hw.cpu_vendor);
            o_str(&o, "\ncpu family\t: ");
            o_u64(&o, hw.cpu_family);
            o_str(&o, "\nmodel\t\t: ");
            o_u64(&o, hw.cpu_model);
            o_str(&o, "\nmodel name\t: ");
            o_str(&o, hw.cpu_brand);
            o_str(&o, "\nstepping\t: ");
            o_u64(&o, hw.cpu_stepping);
            o_str(&o, "\n\n");
        }
        break;
    }
    case PROC_F_UPTIME: {
        uint64_t idle = 0;
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *t = task_by_index(i);
            if (t && t->name[0] == 'i' && t->name[1] == 'd' &&
                t->name[2] == 'l' && t->name[3] == 'e' &&
                t->name[4] == '\0')
                idle = t->cpu_ticks;
        }
        o_ticks(&o, pit_ticks());
        o_ch(&o, ' ');
        o_ticks(&o, idle);
        o_ch(&o, '\n');
        break;
    }
    case PROC_F_VERSION:
        o_str(&o, "TushiOS version 0.14.0 (M14 userspace) "
                  "(x86_64)\n");
        break;
    case PROC_F_MOUNTS:
        o_str(&o, "tushifs / tushifs ");
        o_str(&o, root_read_only ? "ro" : "rw");
        o_str(&o, " 0 0\nproc /proc proc ro 0 0\n"
                  "devfs /dev devtmpfs ro 0 0\n");
        break;
    default:
        return -TUSHI_ENOENT;
    }
    return o.len < cap ? o.len : cap;
}

void procfs_stat(task_t *caller, const procfs_ref_t *ref,
                 tushi_stat_t *out)
{
    memset(out, 0, sizeof(*out));
    out->owner_uid = 0;
    out->owner_gid = 0;
    switch (ref->kind) {
    case PROC_ROOT:
        out->inode = PROC_INO_BASE;
        out->is_dir = 1;
        out->type = TUSHI_TYPE_DIR;
        out->perms = 0555;
        break;
    case PROC_SELF: {
        out->inode = PROC_INO_BASE + 1;
        out->type = TUSHI_TYPE_LINK;
        out->perms = 0777;
        /* size = length of the pid string target */
        int pid = caller ? caller->id : 0;
        int n = 1;
        while (pid >= 10) {
            pid /= 10;
            n++;
        }
        out->size = (uint64_t)n;
        break;
    }
    case PROC_PIDDIR: {
        task_t *t = task_by_pid(ref->pid);
        out->inode = PROC_INO_BASE + 0x1000 + (uint32_t)ref->pid;
        out->is_dir = 1;
        out->type = TUSHI_TYPE_DIR;
        out->perms = 0555;
        if (t) {
            out->owner_uid = (uint32_t)t->uid;
            out->owner_gid = (uint32_t)t->gid;
        }
        break;
    }
    default: { /* PIDFILE / GLOBAL */
        out->type = TUSHI_TYPE_REG;
        out->perms = 0444;
        out->inode = PROC_INO_BASE + 0x2000 +
                     (uint32_t)(ref->pid * 8 + ref->file + 1);
        task_t *t = ref->kind == PROC_PIDFILE
                        ? task_by_pid(ref->pid)
                        : NULL;
        if (t) {
            out->owner_uid = (uint32_t)t->uid;
            out->owner_gid = (uint32_t)t->gid;
        }
        /* Size = generated length (content is deterministic
         * enough at stat time; reads use the open snapshot). */
        char tmp[1024];
        int n = procfs_content(caller, ref, 0, tmp, sizeof(tmp));
        out->size = n > 0 ? (uint64_t)n : 0;
        break;
    }
    }
}

int procfs_list(task_t *caller, const procfs_ref_t *ref,
                int (*cb)(void *ctx, const char *name, int type),
                void *ctx)
{
    (void)caller;
    int rc;
    if (ref->kind == PROC_PIDDIR) {
        if (!task_by_pid(ref->pid))
            return -TUSHI_ENOENT;
        for (unsigned i = 0;
             i < sizeof(pid_names) / sizeof(pid_names[0]); i++)
            if ((rc = cb(ctx, pid_names[i], TUSHI_TYPE_REG)) != 0)
                return rc;
        return 0;
    }
    if (ref->kind != PROC_ROOT)
        return -TUSHI_ENOTDIR;
    for (unsigned i = 0;
         i < sizeof(global_names) / sizeof(global_names[0]); i++)
        if ((rc = cb(ctx, global_names[i], TUSHI_TYPE_REG)) != 0)
            return rc;
    if ((rc = cb(ctx, "self", TUSHI_TYPE_LINK)) != 0)
        return rc;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *t = task_by_index(i);
        if (!t)
            continue;
        char name[16];
        int n = 0;
        int pid = t->id;
        char rev[12];
        int r = 0;
        if (pid == 0)
            rev[r++] = '0';
        while (pid > 0) {
            rev[r++] = (char)('0' + pid % 10);
            pid /= 10;
        }
        while (r)
            name[n++] = rev[--r];
        name[n] = '\0';
        if ((rc = cb(ctx, name, TUSHI_TYPE_DIR)) != 0)
            return rc;
    }
    return 0;
}
