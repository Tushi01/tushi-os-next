/* Ring-3 processes (M3): per-process address space, minimal ELF64
 * loader for embedded user programs, user pointer validation,
 * user-fault termination. The full native loader/SDK is M5; this
 * loader already enforces W^X and user-range rules. */
#ifndef TUSHI_KERNEL_PROCESS_H
#define TUSHI_KERNEL_PROCESS_H

#include <stdint.h>
#include "sched.h"
#include "idt.h" /* regs_t */

#define PROCESS_MAX_FRAMES 160

typedef struct process {
    task_t *task;
    uint64_t pml4_phys;
    uint64_t entry;
    uint64_t user_stack_top;
    uint64_t arg;
    /* Every frame this process owns, freed on reap: user pages,
     * page-table pages and the PML4 itself. */
    uint64_t frames[PROCESS_MAX_FRAMES];
    int frame_count;
} process_t;

/* Create a process from an in-memory ELF64 image. Returns pid or
 * negative error. arg is passed in RDI at entry. */
int process_create(const uint8_t *elf, uint64_t elf_size, uint64_t arg,
                   const char *name);

/* Enter ring 3 for the current task. Never returns. */
_Noreturn void process_enter_current(void);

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
