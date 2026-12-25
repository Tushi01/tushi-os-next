/* Native syscall entry setup (M3, ADR-007). ABI: tushi/syscall.h. */
#ifndef TUSHI_KERNEL_SYSCALL_H
#define TUSHI_KERNEL_SYSCALL_H

#include <stdint.h>

/* Program STAR/LSTAR/SFMASK/EFER.SCE and the per-CPU GS block. */
void syscall_init(uint64_t init_kernel_rsp);

/* Point the syscall entry stack at the next task's kernel stack
 * (called by the scheduler on every switch). */
void syscall_set_kernel_stack(uint64_t rsp);

/* asm entry (arch/x86_64/switch.S), installed in LSTAR. */
void syscall_entry(void);

/* Serial write lock shared by syscall write (atomic user lines). */
void console_write(const char *buf, uint64_t len);

#endif
