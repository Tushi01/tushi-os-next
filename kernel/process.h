/* Ring-3 processes (M3-M6): per-process address space, ELF64 and
 * PE32+ loaders, exec from TushiFS, user pointer validation,
 * mmap/brk, user-fault termination.
 *
 * Personality is detected at exec: ELF with a Tushi PT_NOTE is
 * native, ELF without is Linux, PE32+ is Windows. The syscall
 * dispatcher routes on task->personality. */
#ifndef TUSHI_KERNEL_PROCESS_H
#define TUSHI_KERNEL_PROCESS_H

#include <stdint.h>
#include "sched.h"
#include "idt.h" /* regs_t */

#define PROCESS_MAX_FRAMES 8192 /* ~32 MiB/process incl. tables:
                                   desktop backbuffer+wallpaper at
                                   1920x1080 is ~4050 pages alone
                                   (M11 fase 4 multi-resolution) */
#define PROCESS_MAX_SHM 16
#define PROCESS_MAX_SHARED 8 /* MAP_SHARED file mappings (M16) */
#define PROCESS_MAX_WIN_MODULES 16
#define PROCESS_MAX_SIGNALS 32

/* Linux signal disposition, shared by all threads of the process
 * (CLONE_SIGHAND semantics are therefore always on, declared).
 * handler: 0 = SIG_DFL, 1 = SIG_IGN, else user VA. */
typedef struct {
    uint64_t handler;
    uint64_t flags;    /* SA_* */
    uint64_t restorer; /* SA_RESTORER trampoline VA, 0 = kernel stub */
    uint64_t mask;     /* additional blocked mask during handler */
} sigaction_t;

/* One loaded Windows module (exe or DLL) in this process (M11
 * fase 5): the loader registry behind LoadLibrary/FreeLibrary/
 * GetModuleHandle/GetProcAddress. refcount counts static imports
 * plus LoadLibrary calls; a module is unmapped only when the
 * count reaches 0 and it was not statically imported. */
typedef struct {
    char name[32];     /* lowercase basename, e.g. "kernel32.dll" */
    uint64_t base;
    uint64_t size;     /* SizeOfImage, page rounded */
    uint64_t entry;    /* DllMain VA, 0 if none */
    uint64_t tls_callbacks; /* VA of NULL-terminated callback array */
    int refcount;
    int static_import;
    int tls_index;     /* implicit TLS index, -1 = none */
    uint64_t tls_template_va; /* implicit TLS template in image */
    uint64_t tls_template_size;
    uint64_t tls_zero_fill;
} win_module_t;


typedef struct process {
    task_t *task;
    uint64_t pml4_phys;
    uint64_t entry;
    uint64_t user_stack_top; /* initial RSP in ring 3 */
    uint64_t stack_top;      /* ASLR-randomized stack VMA top */
    uint64_t arg;            /* RDI/RCX at entry */
    uint64_t arg2;           /* RSI/RDX at entry */
    uint64_t image_base;     /* loaded image base VA */
    uint64_t brk_base;       /* Linux heap break (M6) */
    uint64_t brk_cur;
    uint64_t mmap_next;      /* anonymous mmap bump pointer (M5) */
    uint64_t peb;            /* Windows PEB VA, 0 otherwise */
    uint64_t teb;            /* Windows TEB VA, 0 otherwise */
    /* Every frame this process owns, freed on reap: user pages,
     * page-table pages and the PML4 itself. Freed slots are 0. */
    uint64_t frames[PROCESS_MAX_FRAMES];
    int frame_count;
    /* M7 shared-memory mappings (frames owned by the shm object,
     * NOT in frames[]; refcounted in display.c) and the framebuffer
     * mapping (display server only). munmap refuses these ranges. */
    struct { int64_t id; uint64_t va; uint64_t pages; }
        shm_maps[PROCESS_MAX_SHM];
    /* M16 MAP_SHARED file-backed mappings: frames belong to
     * the kernel page cache in process.c (shared by every
     * process mapping the same file page), NOT frames[].
     * munmap must match a whole mapping (declared); writeback
     * on msync/munmap/exec/exit. */
    struct { void *file; uint64_t va; uint64_t offset;
             uint64_t pages; } shared_maps[PROCESS_MAX_SHARED];
    uint64_t fb_va;    /* 0 = no framebuffer mapping */
    uint64_t fb_pages;
    /* M11 fase 5: threads share one process_t. refcount counts
     * live tasks (leader + threads); frames/fds of the address
     * space are freed only when it reaches 0. */
    int refcount;
    int leader_pid;
    int exec_busy; /* an execve load/de-exec is in flight (M12) */
    int gate_users; /* fork/clone/win-thread creations in flight:
                       execve refuses EAGAIN while > 0 and they
                       refuse EAGAIN while exec_busy, so a thread
                       can never be created into (or copy) an
                       image being replaced (review H3) */
    /* Shared fd table (M13, CLONE_FILES): every thread's
     * task_t.fds points here; closed when refcount reaches 0.
     * Fork copies it (refcounts++), execve moves it. */
    int fds[TASK_FD_MAX];
    int fd_flags[TASK_FD_MAX];
    /* Serializes every fd-table mutation of this process
     * (open/dup/close/pipe/fork-copy/exec-CLOEXEC/fcntl flags),
     * review M13 H1. Lock order: fd_mutex -> g_fs_mutex. */
    mutex_t fd_mutex;
    /* ITIMER_REAL/alarm (review M13 M2): per-process, not
     * per-task. Disarmed on execve, not inherited by fork,
     * shared by threads; expiry is delivered to a thread of
     * the group that does not block SIGALRM. */
    uint64_t itimer_deadline; /* tick, 0 = disarmed */
    uint64_t itimer_interval; /* repeat ticks, 0 = once */
    /* Resource limits (M13): [resource][soft,hard], Linux
     * RLIMIT_* numbering 0..15. NOFILE enforced in fd alloc,
     * AS enforced per-mmap, STACK stored/reported (main stack
     * is fixed, declared). Inherited fork, preserved execve. */
    uint64_t rlim[16][2];
    sigaction_t sigactions[PROCESS_MAX_SIGNALS];
    uint64_t sig_restorer_va; /* kernel-provided rt_sigreturn stub */
    win_module_t win_modules[PROCESS_MAX_WIN_MODULES];
    int win_tls_next;         /* next implicit TLS index */
    uint64_t win_tls_slots_va; /* TEB ThreadLocalStoragePointer array */
    uint64_t win_stub_va;     /* DllMain/TLS callback stub page */
    /* /proc/<pid>/cmdline (M14): argv joined by NUL bytes as
     * loaded (truncated at 255), inherited by fork, replaced
     * by execve's new image. cmdline_len excludes any final
     * padding; each argument keeps its terminating NUL. */
    char cmdline[256];
    uint32_t cmdline_len;
} process_t;

/* Create a process from an in-memory ELF64 image (M3 embedded test
 * programs). Returns pid or negative error. arg in RDI at entry. */
int process_create(const uint8_t *elf, uint64_t elf_size, uint64_t arg,
                   const char *name);

/* Spawn a program from the filesystem (M5). Personality is
 * auto-detected from the image. argv strings are kernel copies.
 * force_base != 0 loads a PE image at that base instead of its
 * preferred base (relocation proof in self-tests). */
typedef struct {
    const char *path;
    int argc;
    const char *const *argv;
    int uid;
    int gid;
    uint32_t caps; /* TUSHI_CAP_*; kernel-internal callers (init,
                      self-tests) declare them, the spawn syscall
                      validates them against the parent (M11) */
    int parent_pid;
    uint64_t force_base;
} spawn_opts_t;
int process_spawn(const spawn_opts_t *opts);

/* Replace the calling task's image (Linux execve, M12). path,
 * argv and envp are kernel copies, path absolute normalized.
 * On success never returns (enters ring 3 in the new image,
 * same pid/tgid, fds minus FD_CLOEXEC, cwd/umask/uid/gid and
 * blocked/pending signals preserved, caught handlers reset
 * to SIG_DFL, SIG_IGN kept). Capabilities are CLEARED at
 * commit (review M1: caps are spawn grants, never carried
 * across exec; uid 0 keeps its implicit root caps, and
 * PR_SET_NO_NEW_PRIVS is therefore always respected). On
 * failure returns negative TUSHI_E* with the original image
 * and every thread fully intact: the only EAGAIN paths are
 * before the load (another exec, or a fork/clone creation in
 * flight). After a successful load, sibling threads are
 * SIGKILLed (re-scanned every tick) and de-exec waits until
 * they have all exited -- no timeout that could report
 * failure after killing some of them. Clone/fork during the
 * exec get EAGAIN. Exec from a non-leader thread and exec
 * with fb/shm mappings are honest ENOSYS. No setuid bit
 * exists in TushiFS perms, so no privilege escalation is
 * possible through exec. */
int process_execve(const char *path, int argc,
                   const char *const *argv, int envc,
                   const char *const *envp);
/* Pre-create kernel page-table levels for the exec scratch
 * windows so frame accounting around spawns is stable. */
void process_exec_warmup(void);

/* Anonymous user mmap/munmap for the current process (M5).
 * prot is TUSHI_PROT_*; W+X is refused. */
int64_t process_mmap(uint64_t len, uint64_t prot);
int process_munmap(uint64_t addr, uint64_t len);
/* Linux brk for the current process (M6): addr 0 queries. */
int64_t process_brk(uint64_t addr);

/* Enter ring 3 for the current task. Never returns. */
_Noreturn void process_enter_current(void);

/* Map existing physical frames into the current process at a fresh
 * mmap VA (USER|WRITE|NX, plus extra_flags e.g. PAT). Frames are
 * not tracked as owned. Returns VA or negative error. (M7) */
int64_t process_map_frames(const uint64_t *frames, uint64_t pages,
                           uint64_t extra_flags);
/* Unmap a range mapped by process_map_frames without freeing the
 * frames. 0 ok. (M7) */
int process_unmap_frames(uint64_t va, uint64_t pages);

/* Free all frames owned by a zombie user task. With threads
 * (refcount > 1) only the last task reaps the address space. */
void process_reap(task_t *t);

/* Close the fd table at exit time (Linux semantics), not at
 * reap: a parent reading a pipe from a command-substitution
 * child waits for EOF before wait4, so fds held by the zombie
 * until reap deadlock it (BusyBox ash). Only when this is the
 * last thread (refcount <= 1); with siblings the shared table
 * stays until the last reap. Idempotent: reap closes again. */
void process_close_fds_on_exit(task_t *t);

/* --- M11 fase 5: fork / clone / threads / mprotect / win modules --- */
/* Eager-copy fork of the current Linux process. frame is the
 * parent's syscall frame (child resumes with rax=0). Returns
 * child pid or negative TUSHI_E*. Declared limits: shm/fb
 * mappings are refused, copy is eager (no COW). */
struct syscall_frame;
int process_fork(struct syscall_frame *frame);
/* Clone a thread sharing this address space (Linux clone with
 * CLONE_VM|THREAD, or Windows CreateThread via entry/arg).
 * For Linux, frame+child_stack+tls describe the resume point;
 * for Windows, entry/arg are the trampoline + start routine. */
int process_clone_thread(struct syscall_frame *frame,
                         uint64_t child_stack, uint64_t tls_fs,
                         uint64_t clear_tid_addr);
int process_win_thread(uint64_t entry, uint64_t start, uint64_t param,
                       int *tid_out);
/* Change protections on [addr, addr+len) user pages (Linux
 * mprotect). prot is TUSHI_PROT_*; W+X refused. Pages must be
 * mapped USER. 0 ok. */
int process_mprotect(uint64_t addr, uint64_t len, uint64_t prot);
/* Map a file's bytes (private copy, declared: writes do not go
 * back) at a fresh mmap VA with prot. fd is a VFS fd of the
 * current task. Returns VA or negative TUSHI_E*. */
int64_t process_mmap_file(int fd, uint64_t offset, uint64_t len,
                          uint64_t prot);
/* Linux mmap (M13): anon or file-private, optional MAP_FIXED /
 * MAP_FIXED_NOREPLACE inside the mmap arena (ld-musl segment
 * mapping). addr is the fixed target or an ignored hint.
 * fd < 0 means anonymous. Returns VA or negative TUSHI_E*. */
int64_t process_mmap_linux(uint64_t addr, uint64_t len, uint64_t prot,
                           int fixed, int noreplace, int fd,
                           uint64_t offset);
/* Linux MAP_SHARED on a regular file (M16): page-cache frames
 * shared across processes, loaded from the file, written back
 * on msync/munmap/exec/exit (capped at current file size).
 * PROT_WRITE requires a writable fd, PROT_READ a readable one.
 * Max 4 MiB per mapping, 8 mappings/process (declared). */
int64_t process_mmap_shared_file(int fd, uint64_t offset,
                                 uint64_t len, uint64_t prot);
/* msync: write back shared pages overlapping [addr,addr+len).
 * 0 ok, -TUSHI_ENOMEM when no page in range is mapped. */
int process_msync(uint64_t addr, uint64_t len);
/* Fork with an explicit child stack (clone CLONE_VFORK /
 * posix_spawn shape): eager copy like process_fork, child
 * resumes at child_stack when non-zero. */
int process_fork_stack(struct syscall_frame *frame,
                       uint64_t child_stack);
/* Current RLIMIT_NOFILE soft limit capped to the fd table. */
int process_fd_limit(task_t *t);
/* Read/write bytes in the current process address space through
 * page-table walks (validates USER pages; write needs WRITE).
 * Used for clear_tid, TLS setup and module registry parsing. */
/* Linux madvise (M12): DONTNEED zeroes anonymous arena pages
 * for real; NORMAL/RANDOM/SEQUENTIAL/WILLNEED are advisory
 * no-ops; anything else EINVAL. */
int process_madvise(uint64_t addr, uint64_t len, uint64_t advice);
/* Linux mincore (SWARM track C, grep-sys): vec[i] bit0 = page
 * present in RAM. Unmapped page in range = -TUSHI_ENOMEM,
 * unaligned addr = -TUSHI_EINVAL, bad vec = -TUSHI_EFAULT. */
int process_mincore(uint64_t addr, uint64_t len, uint64_t vec);
/* Linux mremap (M12) for mmap-arena ranges: shrink in place,
 * grow by move+copy (MREMAP_MAYMOVE required to grow). */
int64_t process_mremap(uint64_t addr, uint64_t old_len,
                       uint64_t new_len, uint64_t flags);
int process_rw_current(uint64_t va, void *buf, uint64_t len, int write);
/* Physical address backing a user VA in the current process
 * (present USER page), 0 when unmapped. Process-shared futex
 * key (M16). */
uint64_t process_user_phys(uint64_t va);
/* Same for an arbitrary process (clear_tid shared-futex wake). */
uint64_t process_phys_of(process_t *p, uint64_t va);
/* Read/write another task's address space (clone CHILD_SETTID
 * in the forked child). 0 ok, -1 fault. */
int process_rw_other(task_t *t, uint64_t va, void *buf, uint64_t len,
                     int write);
/* Windows module registry runtime (LoadLibrary & friends):
 * implemented in process.c next to the PE loader. All return
 * negative TUSHI_E* on failure. */
int64_t win_load_library(uint64_t user_name, uint64_t user_out);
int64_t win_free_library(uint64_t base, uint64_t phase, uint64_t user_out);
int64_t win_get_module(uint64_t user_name, uint64_t user_out);
int64_t win_get_proc(uint64_t base, uint64_t user_name_or_ord,
                     uint64_t user_out);

/* Validate + copy user memory of the current process. Every page
 * must be present + USER (plus WRITE for copy_to_user). 0 ok,
 * -TUSHI_EFAULT otherwise. */
int user_range_writable(uint64_t addr, uint64_t len);
int copy_from_user(void *dst, uint64_t user_src, uint64_t len);
int copy_to_user(uint64_t user_dst, const void *src, uint64_t len);

/* IDT hook: exception from ring 3. Logs and terminates the process;
 * returns 1 if handled (never actually returns to the faulting
 * context), 0 if the fault was not from user mode. */
int handle_user_exception(regs_t *r);

#endif
