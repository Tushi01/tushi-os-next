/* x86-64 hardware abstraction layer: thin inline wrappers over the
 * privileged instructions the kernel needs. Header-only, no state.
 * All functions assume ring 0. */
#ifndef TUSHI_ARCH_X86_64_HAL_H
#define TUSHI_ARCH_X86_64_HAL_H

#include <stdint.h>

/* MSR numbers */
#define HAL_MSR_EFER 0xC0000080u
#define HAL_MSR_PAT  0x00000277u

/* EFER bits */
#define HAL_EFER_NXE (1ull << 11) /* no-execute enable */

/* CR0 bits */
#define HAL_CR0_WP   (1ull << 16) /* write protect: ring 0 honours RO pages */

/* CR4 bits (track E hardening) */
#define HAL_CR4_SMEP (1ull << 20) /* ring 0 cannot exec user pages */
#define HAL_CR4_SMAP (1ull << 21) /* ring 0 cannot touch user pages
                                   * unless RFLAGS.AC=1 (stac) */
#define HAL_RFLAGS_AC (1ull << 18)

/* --- port I/O --- */

static inline void hal_outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t hal_inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void hal_outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint16_t hal_inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void hal_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t hal_inl(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* --- interrupt flag / CPU idle --- */

static inline void hal_cli(void)
{
    __asm__ volatile("cli" ::: "memory");
}

static inline void hal_sti(void)
{
    __asm__ volatile("sti" ::: "memory");
}

static inline void hal_hlt(void)
{
    __asm__ volatile("hlt" ::: "memory");
}

static inline void hal_pause(void)
{
    __asm__ volatile("pause" ::: "memory");
}

/* --- identification / timestamp --- */

static inline uint64_t hal_rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline void hal_cpuid(uint32_t leaf, uint32_t subleaf,
                             uint32_t *eax, uint32_t *ebx,
                             uint32_t *ecx, uint32_t *edx)
{
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(subleaf));
}

/* --- control registers --- */

static inline uint64_t hal_read_cr0(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline uint64_t hal_read_cr2(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

static inline uint64_t hal_read_cr3(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

static inline uint64_t hal_read_cr4(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static inline void hal_write_cr0(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory");
}

static inline void hal_write_cr3(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(value) : "memory");
}

static inline void hal_write_cr4(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory");
}

/* Invalidate the TLB entry for one virtual address. */
static inline void hal_invlpg(uint64_t va)
{
    __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
}

/* --- model-specific registers --- */

static inline uint64_t hal_rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void hal_wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr"
                     :
                     : "c"(msr), "a"((uint32_t)value),
                       "d"((uint32_t)(value >> 32))
                     : "memory");
}

/* SMAP user-access window. STAC/CLAC #UD on CPUs without
 * SMAP, so callers must gate on g_smap_enabled (idt.h). */
static inline void hal_stac(void)
{
    __asm__ volatile("stac" ::: "memory");
}
static inline void hal_clac(void)
{
    __asm__ volatile("clac" ::: "memory");
}

/* --- flags --- */

static inline uint64_t hal_read_rflags(void)
{
    uint64_t value;
    __asm__ volatile("pushfq; popq %0" : "=r"(value) : : "memory");
    return value;
}

#endif /* TUSHI_ARCH_X86_64_HAL_H */
