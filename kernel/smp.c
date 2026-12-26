/* SMP bring-up, per-CPU state, IPI ping, work queue, TLB
 * shootdown. See smp.h for the model and its declared limits. */
#include "smp.h"
#include "apic.h"
#include "gdt.h"
#include "hal.h"
#include "idt.h"
#include "kernel.h"
#include "log.h"
#include "pit.h"
#include "random.h"
#include "vmm.h"

#define TRAMP_PA 0x8000ULL
#define MAILBOX_OFF 0xF00u
#define AP_STACK_SIZE 16384u
#define AP_IST_SIZE 4096u

static percpu_t g_percpu[SMP_MAX_CPUS];
static int g_online = 1;
static const char *g_skip_reason = "not-initialised";

/* Per-AP GDT/TSS/stacks: APs never share the BSP TSS (rsp0/IST are
 * per-CPU state) and never run ring 3, but the descriptor layout
 * matches the BSP so selectors mean the same thing everywhere. */
static gdt_entry g_ap_gdt[SMP_MAX_CPUS][7] __attribute__((aligned(16)));
static tss_t g_ap_tss[SMP_MAX_CPUS] __attribute__((aligned(16)));
static uint8_t g_ap_stacks[SMP_MAX_CPUS][AP_STACK_SIZE]
    __attribute__((aligned(16)));
static uint8_t g_ap_ist[SMP_MAX_CPUS][AP_IST_SIZE]
    __attribute__((aligned(16)));

extern char ap_tramp_start[], ap_tramp_end[], ap_tramp_gdt[];

const char *smp_skip_reason(void) { return g_skip_reason; }
int smp_online_count(void) { return g_online; }

const percpu_t *smp_percpu(int index)
{
    if (index < 0 || index >= SMP_MAX_CPUS)
        return NULL;
    return &g_percpu[index];
}

int smp_current_index(void)
{
    if (!apic_active())
        return 0;
    uint32_t id = apic_current_id();
    for (int i = 0; i < SMP_MAX_CPUS; i++)
        if (g_percpu[i].online && g_percpu[i].apic_id == id)
            return i;
    return 0;
}

void smp_ap_timer_tick(void)
{
    g_percpu[smp_current_index()].timer_ticks++;
}

/* ---- IPI handlers ---- */

static void ipi_ping_irq(regs_t *r)
{
    (void)r;
    g_percpu[smp_current_index()].ipi_pings++;
}

static volatile uint64_t g_shootdown_va;
static volatile uint32_t g_shootdown_acks;

static void tlb_shootdown_irq(regs_t *r)
{
    (void)r;
    hal_invlpg(g_shootdown_va);
    __atomic_add_fetch(&g_shootdown_acks, 1u, __ATOMIC_RELEASE);
}

void smp_tlb_shootdown(uint64_t va)
{
    if (!apic_active() || g_online <= 1)
        return;
    int aps = 0;
    for (int i = 1; i < SMP_MAX_CPUS; i++)
        if (g_percpu[i].online)
            aps++;
    if (!aps)
        return;
    g_shootdown_va = va;
    __atomic_store_n(&g_shootdown_acks, 0u, __ATOMIC_RELEASE);
    for (int i = 1; i < SMP_MAX_CPUS; i++)
        if (g_percpu[i].online)
            apic_send_ipi(g_percpu[i].apic_id, APIC_VECTOR_TLB);
    /* Bounded wait: a wedged AP must not hang the BSP (the stale
     * entry is a kernel mapping; APs run no user code). The bound
     * is generous for TCG; hitting it is logged, never silent. */
    uint64_t guard = 0;
    while (__atomic_load_n(&g_shootdown_acks, __ATOMIC_ACQUIRE) <
           (uint32_t)aps) {
        if (++guard > 200000000ULL) {
            klog(LOG_WARN, "smp", "tlb shootdown ack timeout va=%x",
                 va);
            return;
        }
        hal_pause();
    }
}

int smp_ipi_ping_test(void)
{
    if (!apic_active() || g_online <= 1)
        return 0;
    uint64_t before[SMP_MAX_CPUS];
    int aps = 0;
    for (int i = 1; i < SMP_MAX_CPUS; i++) {
        before[i] = g_percpu[i].ipi_pings;
        if (g_percpu[i].online) {
            aps++;
            if (apic_send_ipi(g_percpu[i].apic_id,
                              APIC_VECTOR_IPI_PING) != 0)
                return 0;
        }
    }
    uint64_t deadline = pit_ticks() + 100;
    for (;;) {
        int done = 1;
        for (int i = 1; i < SMP_MAX_CPUS; i++)
            if (g_percpu[i].online &&
                g_percpu[i].ipi_pings <= before[i])
                done = 0;
        if (done)
            return aps > 0;
        if (pit_ticks() >= deadline)
            return 0;
        hal_hlt();
    }
}

/* ---- work queue: one job at a time, claimed by its target AP ---- */

static struct {
    volatile uint32_t state; /* 0 idle, 1 pending, 2 done */
    int target;
    uint64_t seed;
    volatile uint64_t result;
} g_job;

static uint64_t job_checksum(uint64_t seed)
{
    uint64_t x = seed | 1u;
    for (int i = 0; i < 100000; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x += 0x9E3779B97F4A7C15ULL;
    }
    return x;
}

static void ap_work_poll(int idx)
{
    if (__atomic_load_n(&g_job.state, __ATOMIC_ACQUIRE) == 1 &&
        g_job.target == idx) {
        uint64_t result = job_checksum(g_job.seed);
        g_job.result = result;
        g_percpu[idx].jobs_done++;
        g_percpu[idx].jobs_result ^= result;
        __atomic_store_n(&g_job.state, 2u, __ATOMIC_RELEASE);
    }
}

int smp_work_test(void)
{
    if (!apic_active() || g_online <= 1)
        return 0;
    int tested = 0;
    for (int i = 1; i < SMP_MAX_CPUS; i++) {
        if (!g_percpu[i].online)
            continue;
        uint64_t seed = 0x54555348494E5854ULL ^ (uint64_t)(i * 0x1000193);
        uint64_t expect = job_checksum(seed);
        uint64_t jobs_before = g_percpu[i].jobs_done;
        g_job.target = i;
        g_job.seed = seed;
        g_job.result = 0;
        __atomic_store_n(&g_job.state, 1u, __ATOMIC_RELEASE);
        apic_send_ipi(g_percpu[i].apic_id, APIC_VECTOR_IPI_PING);
        uint64_t deadline = pit_ticks() + 200;
        while (__atomic_load_n(&g_job.state, __ATOMIC_ACQUIRE) != 2) {
            if (pit_ticks() >= deadline)
                return 0;
            hal_hlt();
        }
        if (g_job.result != expect ||
            g_percpu[i].jobs_done != jobs_before + 1)
            return 0;
        tested++;
    }
    return tested > 0;
}

/* ---- AP entry (higher-half, kernel page tables, cli) ---- */

static void ap_load_gdt(int idx)
{
    gdt_entry *g = g_ap_gdt[idx];
    tss_t *tss = &g_ap_tss[idx];
    uint8_t *b = (uint8_t *)tss;
    for (unsigned i = 0; i < sizeof(*tss); i++)
        b[i] = 0;
    tss->rsp[0] = (uint64_t)(uintptr_t)(g_ap_stacks[idx] + AP_STACK_SIZE);
    tss->ist[0] = (uint64_t)(uintptr_t)(g_ap_ist[idx] + AP_IST_SIZE);
    tss->iomap_base = (uint16_t)sizeof(*tss);
    gdt_encode(&g[0], 0, 0, 0x00, 0x0);
    gdt_encode(&g[1], 0, 0xFFFFF, 0x9A, 0xA); /* kernel CS */
    gdt_encode(&g[2], 0, 0xFFFFF, 0x92, 0xC); /* kernel DS */
    gdt_encode(&g[3], 0, 0xFFFFF, 0xF2, 0xC); /* user DS */
    gdt_encode(&g[4], 0, 0xFFFFF, 0xFA, 0xA); /* user CS */
    uint64_t tss_base = (uint64_t)(uintptr_t)tss;
    gdt_encode(&g[5], tss_base, (uint32_t)sizeof(*tss) - 1, 0x89, 0x0);
    *(uint64_t *)(uintptr_t)&g[6] = tss_base >> 32;

    struct __attribute__((packed)) {
        uint16_t limit;
        uint64_t base;
    } gdtr = {(uint16_t)(7 * sizeof(gdt_entry) - 1),
              (uint64_t)(uintptr_t)g};
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq %1\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw %w2, %%ds\n\t"
        "movw %w2, %%es\n\t"
        "movw %w2, %%ss\n\t"
        "ltr %w3\n\t"
        :
        : "m"(gdtr), "r"((uint64_t)GDT_KERNEL_CS),
          "r"((uint16_t)GDT_KERNEL_DS), "r"((uint16_t)GDT_TSS)
        : "rax", "memory");
}

static _Noreturn void ap_entry(int idx)
{
    /* Same PAT as the BSP (framebuffer WC entry); CR4/EFER/CR0
     * protections were set by the trampoline. */
    hal_wrmsr(HAL_MSR_PAT, 0x0007040100070406ULL);
    /* Same SMEP/SMAP posture as the BSP (track E). */
    {
        cpu_hardening_t hf = cpu_hardening_features();
        uint64_t cr4 = hal_read_cr4();
        if (hf.smep)
            cr4 |= HAL_CR4_SMEP;
        if (hf.smap)
            cr4 |= HAL_CR4_SMAP;
        hal_write_cr4(cr4);
    }
    ap_load_gdt(idx);
    idt_load();
    apic_init_ap();
    __atomic_store_n(&g_percpu[idx].online, 1u, __ATOMIC_RELEASE);
    hal_sti();
    for (;;) {
        ap_work_poll(idx);
        hal_hlt(); /* woken by LAPIC timer / IPI */
    }
}

static void wait_ticks(uint64_t n)
{
    uint64_t deadline = pit_ticks() + n;
    while (pit_ticks() < deadline)
        hal_hlt();
}

int smp_init(const acpi_info_t *info)
{
    g_percpu[0].apic_id = apic_bsp_id();
    g_percpu[0].online = 1;
    g_online = 1;
    if (!apic_active()) {
        g_skip_reason = "apic-inactive";
        return 1;
    }
    if (!info || info->cpu_stored <= 1) {
        g_skip_reason = "single-cpu";
        return 1;
    }
    uint64_t blob = (uint64_t)(ap_tramp_end - ap_tramp_start);
    if (blob >= MAILBOX_OFF) {
        g_skip_reason = "trampoline-too-big";
        return 1;
    }
    /* The trampoline page must be direct-mapped RAM (conventional
     * low memory) so the BSP can write it; otherwise skip SMP
     * rather than poke an unmapped/MMIO address. */
    uint64_t pte = 0;
    if (vmm_walk(&g_vmm, DIRECT_BASE + TRAMP_PA, &pte, NULL) != 0 ||
        !(pte & VMM_PRESENT)) {
        g_skip_reason = "trampoline-page-unmapped";
        return 1;
    }
    vector_register(APIC_VECTOR_IPI_PING, ipi_ping_irq);
    vector_register(APIC_VECTOR_TLB, tlb_shootdown_irq);

    uint8_t *page = phys_ptr(TRAMP_PA);
    memset(page, 0, 4096);
    memcpy(page, ap_tramp_start, (size_t)blob);
    /* GDTR in the mailbox: limit + physical GDT base. */
    uint16_t gdt_limit = (uint16_t)(5 * 8 - 1);
    uint32_t gdt_base = (uint32_t)(TRAMP_PA +
                                   (uint64_t)(ap_tramp_gdt -
                                              ap_tramp_start));
    memcpy(page + MAILBOX_OFF + 0x20, &gdt_limit, 2);
    memcpy(page + MAILBOX_OFF + 0x22, &gdt_base, 4);

    /* Identity-map the trampoline RX (supervisor only) in the
     * kernel tables for bring-up; removed below. Process tables
     * copy only the kernel half (PML4 256..511), so ring 3 never
     * sees this page. */
    if (kernel_map(TRAMP_PA, TRAMP_PA, VMM_PRESENT) != 0) {
        g_skip_reason = "trampoline-map-failed";
        return 1;
    }
    hal_invlpg(TRAMP_PA);

    int idx = 1;
    for (uint32_t i = 0; i < info->cpu_stored && idx < SMP_MAX_CPUS;
         i++) {
        uint32_t id = info->cpus[i].apic_id;
        if (id == apic_bsp_id())
            continue;
        g_percpu[idx].apic_id = id;
        g_percpu[idx].online = 0;
        uint64_t cr3 = kernel_pml4_phys();
        uint64_t entry = (uint64_t)(uintptr_t)ap_entry;
        uint64_t stack =
            (uint64_t)(uintptr_t)(g_ap_stacks[idx] + AP_STACK_SIZE);
        uint32_t cpu_idx = (uint32_t)idx;
        memcpy(page + MAILBOX_OFF + 0x00, &cr3, 8);
        memcpy(page + MAILBOX_OFF + 0x08, &entry, 8);
        memcpy(page + MAILBOX_OFF + 0x10, &stack, 8);
        memcpy(page + MAILBOX_OFF + 0x18, &cpu_idx, 4);

        klog(LOG_INFO, "smp", "starting AP idx=%u apic_id=%u",
             (uint64_t)idx, (uint64_t)id);
        /* Intel MP sequence: INIT, wait, SIPI, wait, SIPI again
         * only if the AP has not come online. */
        apic_send_init_sipi(id, 0, 0);
        wait_ticks(1); /* 10 ms */
        apic_send_init_sipi(id, 1, (uint32_t)(TRAMP_PA >> 12));
        uint64_t deadline = pit_ticks() + 50;
        while (!g_percpu[idx].online && pit_ticks() < deadline)
            hal_hlt();
        if (!g_percpu[idx].online) {
            apic_send_init_sipi(id, 1, (uint32_t)(TRAMP_PA >> 12));
            deadline = pit_ticks() + 100;
            while (!g_percpu[idx].online && pit_ticks() < deadline)
                hal_hlt();
        }
        if (!g_percpu[idx].online) {
            /* Stop here: a late-starting AP would read the next
             * CPU's mailbox. Partial SMP is declared by the count. */
            klog(LOG_WARN, "smp", "AP apic_id=%u did not start",
                 (uint64_t)id);
            g_skip_reason = "ap-start-timeout";
            break;
        }
        klog(LOG_INFO, "smp", "AP idx=%u online", (uint64_t)idx);
        g_online++;
        idx++;
    }

    /* Bring-up done: drop the identity map everywhere (this also
     * exercises the TLB-shootdown IPI for real) and scrub the page. */
    uint64_t old = 0;
    if (kernel_unmap(TRAMP_PA, &old) == 0)
        hal_invlpg(TRAMP_PA);
    memset(page, 0, 4096);
    if (g_online > 1)
        g_skip_reason = "none";
    klog(LOG_INFO, "smp", "cpus online=%u", (uint64_t)g_online);
    return g_online;
}
