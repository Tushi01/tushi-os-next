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

#define PROCESS_MAX_FRAMES 4096 /* ~16 MiB/process incl. tables (M7:
                                   desktop backbuffer+wallpaper at
                                   1280x800; higher resolutions NOT
                                   TESTED, static table size) */
#define PROCESS_MAX_SHM 16

typedef struct process {
    task_t *task;
    uint64_t pml4_phys;
    uint64_t entry;
    uint64_t user_stack_top; /* initial RSP in ring 3 */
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
    uint64_t fb_va;    /* 0 = no framebuffer mapping */
    uint64_t fb_pages;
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

/* Free all frames owned by a zombie user task. */
void process_reap(task_t *t);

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
