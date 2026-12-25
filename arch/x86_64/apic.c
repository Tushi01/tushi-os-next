/* Local APIC + I/O APIC driver. See apic.h for the model. */
#include "apic.h"
#include "hal.h"
#include "idt.h"
#include "pic.h"
#include "pit.h"
#include "kernel.h" /* kernel_mmio_map */
#include "log.h"
#include "serial.h"

/* Local APIC register offsets (xAPIC MMIO, 16-byte spaced). */
#define LAPIC_ID       0x020u
#define LAPIC_VERSION  0x030u
#define LAPIC_TPR      0x080u
#define LAPIC_EOI      0x0B0u
#define LAPIC_SVR      0x0F0u
#define LAPIC_ICR_LO   0x300u
#define LAPIC_ICR_HI   0x310u
#define LAPIC_LVT_TIMER 0x320u
#define LAPIC_LVT_LINT0 0x350u
#define LAPIC_LVT_LINT1 0x360u
#define LAPIC_LVT_ERROR 0x370u
#define LAPIC_TIMER_ICR 0x380u /* initial count */
#define LAPIC_TIMER_CCR 0x390u /* current count */
#define LAPIC_TIMER_DCR 0x3E0u /* divide configuration */

#define LVT_MASKED     (1u << 16)
#define LVT_PERIODIC   (1u << 17)
#define SVR_ENABLE     (1u << 8)
#define TIMER_DIV_16   0x3u /* DCR encoding: divide by 16 */

#define MSR_APIC_BASE  0x1Bu
#define APIC_BASE_ENABLE (1ULL << 11)
#define APIC_BASE_X2APIC (1ULL << 10)
#define APIC_BASE_MASK   0xFFFFF000ULL

/* I/O APIC registers (indirect via IOREGSEL/IOWIN). */
#define IOAPIC_ID      0x00u
#define IOAPIC_VERSION 0x01u
#define IOAPIC_REDIR   0x10u /* + 2*n low, + 2*n + 1 high */

#define REDIR_MASKED   (1ULL << 16)
#define REDIR_LOW_POL  (1ULL << 13)
#define REDIR_LEVEL    (1ULL << 15)

static volatile uint32_t *g_lapic; /* MMIO window, BSP-mapped */
static struct {
    volatile uint32_t *regs;
    uint32_t gsi_base;
    uint32_t entries; /* redirection entries */
} g_ioapics[ACPI_MAX_IOAPICS];
static uint32_t g_ioapic_n;
static int g_active;
static uint32_t g_bsp_id;
static uint32_t g_timer_counts; /* per 10 ms */
static const char *g_reason = "not-initialised";

/* Legacy IRQ routing state, tracked in both modes so the switch
 * (and a revert) can restore exactly the lines drivers opened. */
static uint8_t g_irq_open[16];
static struct {
    int ioapic;      /* index into g_ioapics, -1 = unroutable */
    uint32_t pin;    /* redirection entry index */
    uint64_t entry;  /* programmed value without the mask bit */
} g_route[16];

static uint32_t lapic_read(uint32_t off)
{
    return g_lapic[off / 4];
}
static void lapic_write(uint32_t off, uint32_t v)
{
    g_lapic[off / 4] = v;
}

static uint32_t ioapic_read(int idx, uint32_t reg)
{
    g_ioapics[idx].regs[0] = reg;      /* IOREGSEL */
    return g_ioapics[idx].regs[4];     /* IOWIN at +0x10 */
}
static void ioapic_write(int idx, uint32_t reg, uint32_t v)
{
    g_ioapics[idx].regs[0] = reg;
    g_ioapics[idx].regs[4] = v;
}
static void ioapic_write_entry(int idx, uint32_t pin, uint64_t entry)
{
    /* High dword first while masked, then low (which carries the
     * mask bit): never expose a half-programmed unmasked entry. */
    ioapic_write(idx, IOAPIC_REDIR + 2 * pin + 1,
                 (uint32_t)(entry >> 32));
    ioapic_write(idx, IOAPIC_REDIR + 2 * pin, (uint32_t)entry);
}

int apic_active(void) { return g_active; }
const char *apic_fallback_reason(void) { return g_reason; }
uint32_t apic_bsp_id(void) { return g_bsp_id; }
uint32_t apic_timer_counts(void) { return g_timer_counts; }
uint32_t apic_ioapic_count(void) { return g_ioapic_n; }

uint32_t apic_current_id(void)
{
    if (!g_lapic)
        return 0;
    return lapic_read(LAPIC_ID) >> 24;
}

void apic_eoi(void)
{
    if (g_active && g_lapic)
        lapic_write(LAPIC_EOI, 0);
}

/* EOI for the tick path (sched_tick runs inside the timer IRQ and
 * must EOI before a possible context switch, in either mode). */
void irq_eoi_tick(void)
{
    if (g_active)
        apic_eoi();
    else
        pic_eoi(0);
}

void irq_unmask(uint8_t irq)
{
    if (irq >= 16)
        return;
    g_irq_open[irq] = 1;
    if (!g_active) {
        pic_unmask(irq);
        return;
    }
    if (irq == 0)
        return; /* PIT retired in APIC mode: entry stays masked */
    if (g_route[irq].ioapic >= 0)
        ioapic_write_entry(g_route[irq].ioapic, g_route[irq].pin,
                           g_route[irq].entry);
}

void irq_mask(uint8_t irq)
{
    if (irq >= 16)
        return;
    g_irq_open[irq] = 0;
    if (!g_active) {
        pic_mask(irq);
        return;
    }
    if (g_route[irq].ioapic >= 0)
        ioapic_write_entry(g_route[irq].ioapic, g_route[irq].pin,
                           g_route[irq].entry | REDIR_MASKED);
}

/* System tick from the local APIC timer. Only the BSP advances the
 * global tick/scheduler; AP timers count per-CPU ticks (smp.c). */
extern void smp_ap_timer_tick(void);
static void lapic_timer_irq(regs_t *r)
{
    (void)r;
    if (apic_current_id() == g_bsp_id)
        pit_tick_isr();
    else
        smp_ap_timer_tick();
}

/* LINT0 carries the 8259 PIC output (ExtINT) on PC hardware: it
 * must stay unmasked with ExtINT delivery until the atomic switch,
 * or masking it kills the PIT tick calibration waits on. APs mask
 * it (ExtINT belongs to the BSP only). */
static void lapic_enable_common(int extint)
{
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, SVR_ENABLE | APIC_VECTOR_SPURIOUS);
    lapic_write(LAPIC_LVT_LINT0,
                extint ? (7u << 8) /* ExtINT delivery */ : LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT1, LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LVT_MASKED);
    lapic_write(LAPIC_TIMER_DCR, TIMER_DIV_16);
}

void apic_init_ap(void)
{
    lapic_enable_common(0);
    lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | APIC_VECTOR_TIMER);
    lapic_write(LAPIC_TIMER_ICR, g_timer_counts);
}

int apic_send_ipi(uint32_t apic_id, uint32_t vector)
{
    if (!g_active || !g_lapic)
        return -1;
    uint64_t guard = 0;
    while (lapic_read(LAPIC_ICR_LO) & (1u << 12)) { /* delivery busy */
        if (++guard > 1000000)
            return -1;
        hal_pause();
    }
    lapic_write(LAPIC_ICR_HI, apic_id << 24);
    /* Fixed delivery, physical destination, assert, edge. */
    lapic_write(LAPIC_ICR_LO, vector | (1u << 14));
    guard = 0;
    while (lapic_read(LAPIC_ICR_LO) & (1u << 12)) {
        if (++guard > 1000000)
            return -1;
        hal_pause();
    }
    return 0;
}

/* INIT/SIPI need raw ICR access with mode bits; smp.c uses this. */
int apic_send_init_sipi(uint32_t apic_id, int sipi, uint32_t vector_page);

int apic_send_init_sipi(uint32_t apic_id, int sipi, uint32_t vector_page)
{
    if (!g_active || !g_lapic)
        return -1;
    uint64_t guard = 0;
    while (lapic_read(LAPIC_ICR_LO) & (1u << 12)) {
        if (++guard > 1000000)
            return -1;
        hal_pause();
    }
    lapic_write(LAPIC_ICR_HI, apic_id << 24);
    if (sipi) {
        /* Start-up IPI: delivery mode 110, vector = page number. */
        lapic_write(LAPIC_ICR_LO,
                    (6u << 8) | (1u << 14) | (vector_page & 0xFFu));
    } else {
        /* INIT: delivery mode 101, assert, EDGE trigger (bit 15
         * clear). Level-triggered INIT assert is the obsolete
         * 82489DX sequence and never completes delivery on QEMU. */
        lapic_write(LAPIC_ICR_LO, (5u << 8) | (1u << 14));
    }
    guard = 0;
    while (lapic_read(LAPIC_ICR_LO) & (1u << 12)) {
        if (++guard > 1000000)
            return -1;
        hal_pause();
    }
    return 0;
}

static int fallback(const char *reason)
{
    g_reason = reason;
    klog(LOG_WARN, "apic", "fallback PIC+PIT: %s", reason);
    return 0;
}

/* Restore PIC+PIT after a failed post-switch verification. The PIT
 * channel was never stopped, only its IRQ line was masked at the
 * PIC, so remap + reopen tracked lines brings the tick back. */
static void revert_to_pic(void)
{
    hal_cli();
    if (g_lapic) {
        lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
        lapic_write(LAPIC_LVT_LINT0, 7u << 8); /* ExtINT back on */
    }
    g_active = 0;
    pic_remap();
    for (int i = 0; i < 16; i++)
        if (g_irq_open[i])
            pic_unmask((uint8_t)i);
    hal_sti();
}

int apic_init_bsp(const acpi_info_t *info, int force_pic)
{
    if (force_pic)
        return fallback("forced-noapic");
    if (!info || !(info->tables_found & ACPI_TABLE_MADT))
        return fallback("no-madt");
    if (info->lapic_addr == 0 || info->cpu_stored == 0)
        return fallback("no-lapic-in-madt");
    if (info->ioapic_stored == 0)
        return fallback("no-ioapic-in-madt");

    uint32_t eax, ebx, ecx, edx;
    hal_cpuid(1, 0, &eax, &ebx, &ecx, &edx);
    if (!(edx & (1u << 9))) /* CPUID.1:EDX.APIC */
        return fallback("cpu-no-apic");
    uint64_t apic_base = hal_rdmsr(MSR_APIC_BASE);
    if (!(apic_base & APIC_BASE_ENABLE))
        return fallback("apic-disabled-in-msr");
    if (apic_base & APIC_BASE_X2APIC)
        return fallback("x2apic-mode-unsupported");
    uint64_t lapic_pa = apic_base & APIC_BASE_MASK;
    if (lapic_pa == 0)
        lapic_pa = info->lapic_addr;

    void *mmio = kernel_mmio_map(lapic_pa, 4096);
    if (!mmio)
        return fallback("lapic-mmio-map-failed");
    g_lapic = (volatile uint32_t *)mmio;
    g_bsp_id = apic_current_id();
    int bsp_listed = 0;
    for (uint32_t i = 0; i < info->cpu_stored; i++)
        if (info->cpus[i].apic_id == g_bsp_id)
            bsp_listed = 1;
    if (!bsp_listed)
        return fallback("bsp-not-in-madt");

    g_ioapic_n = 0;
    for (uint32_t i = 0; i < info->ioapic_stored; i++) {
        void *regs = kernel_mmio_map(info->ioapics[i].addr, 4096);
        if (!regs)
            return fallback("ioapic-mmio-map-failed");
        g_ioapics[g_ioapic_n].regs = (volatile uint32_t *)regs;
        g_ioapics[g_ioapic_n].gsi_base = info->ioapics[i].gsi_base;
        uint32_t ver = ioapic_read((int)g_ioapic_n, IOAPIC_VERSION);
        g_ioapics[g_ioapic_n].entries = ((ver >> 16) & 0xFFu) + 1;
        if (g_ioapics[g_ioapic_n].entries == 0 ||
            g_ioapics[g_ioapic_n].entries > 64)
            return fallback("ioapic-bad-version");
        g_ioapic_n++;
    }

    /* Route legacy IRQs: GSI/polarity/trigger from MADT overrides,
     * identity GSI + ISA defaults (active-high, edge) otherwise. */
    for (int irq = 0; irq < 16; irq++) {
        uint32_t gsi = (uint32_t)irq;
        uint16_t flags = 0;
        for (uint32_t i = 0; i < info->override_count; i++) {
            const acpi_override_t *ov = &info->overrides[i];
            if (ov->bus == 0 && ov->source_irq == (uint8_t)irq) {
                gsi = ov->gsi;
                flags = ov->flags;
            }
        }
        g_route[irq].ioapic = -1;
        for (uint32_t i = 0; i < g_ioapic_n; i++) {
            uint32_t base = g_ioapics[i].gsi_base;
            if (gsi >= base && gsi - base < g_ioapics[i].entries) {
                uint64_t entry = (uint64_t)(32 + irq) |
                                 ((uint64_t)g_bsp_id << 56);
                if ((flags & 3u) == 3u) /* polarity: active low */
                    entry |= REDIR_LOW_POL;
                if (((flags >> 2) & 3u) == 3u) /* trigger: level */
                    entry |= REDIR_LEVEL;
                g_route[irq].ioapic = (int)i;
                g_route[irq].pin = gsi - base;
                g_route[irq].entry = entry;
                break;
            }
        }
        if (g_route[irq].ioapic < 0 &&
            (irq == 1 || irq == 4 || irq == 12))
            return fallback("ioapic-missing-isa-gsi");
    }

    /* Calibrate the LAPIC timer against the PIT (still the tick
     * source, via PIC): counts elapsed over 20 ticks = 200 ms. */
    lapic_enable_common(1);
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED | APIC_VECTOR_TIMER);
    uint64_t t0 = pit_ticks();
    while (pit_ticks() == t0)
        hal_hlt();
    t0 = pit_ticks();
    lapic_write(LAPIC_TIMER_ICR, 0xFFFFFFFFu);
    while (pit_ticks() < t0 + 20)
        hal_hlt();
    uint32_t elapsed = 0xFFFFFFFFu - lapic_read(LAPIC_TIMER_CCR);
    lapic_write(LAPIC_TIMER_ICR, 0);
    g_timer_counts = elapsed / 20;
    if (g_timer_counts < 1000 || g_timer_counts > 100000000u)
        return fallback("lapic-timer-calibration-implausible");

    /* Program every redirection entry masked, then switch atomically
     * (cli): mask both PICs, start the periodic LAPIC timer, open
     * the I/O APIC lines drivers already opened (except PIT IRQ0). */
    for (uint32_t i = 0; i < g_ioapic_n; i++)
        for (uint32_t pin = 0; pin < g_ioapics[i].entries; pin++)
            ioapic_write_entry((int)i, pin, REDIR_MASKED | 0x30u);
    for (int irq = 0; irq < 16; irq++)
        if (g_route[irq].ioapic >= 0)
            ioapic_write_entry(g_route[irq].ioapic, g_route[irq].pin,
                               g_route[irq].entry | REDIR_MASKED);

    vector_register(APIC_VECTOR_TIMER, lapic_timer_irq);
    hal_cli();
    pic_mask_all();
    lapic_write(LAPIC_LVT_LINT0, LVT_MASKED); /* PIC path closed */
    g_active = 1;
    lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | APIC_VECTOR_TIMER);
    lapic_write(LAPIC_TIMER_ICR, g_timer_counts);
    for (int irq = 1; irq < 16; irq++)
        if (g_irq_open[irq] && g_route[irq].ioapic >= 0)
            ioapic_write_entry(g_route[irq].ioapic, g_route[irq].pin,
                               g_route[irq].entry);
    hal_sti();

    /* Prove the new tick source actually ticks before trusting it
     * with the scheduler; otherwise revert to PIC+PIT for real. */
    uint64_t start = pit_ticks();
    uint64_t guard = 0;
    while (pit_ticks() < start + 15) {
        hal_hlt();
        if (++guard > 1000000) {
            revert_to_pic();
            return fallback("lapic-timer-not-ticking");
        }
    }
    g_reason = "none";
    klog(LOG_INFO, "apic",
         "LAPIC id=%u ioapics=%u timer_counts_10ms=%u tick=lapic",
         (uint64_t)g_bsp_id, (uint64_t)g_ioapic_n,
         (uint64_t)g_timer_counts);
    return 1;
}
