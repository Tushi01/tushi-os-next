/* SMP per-CPU state. Bring-up (INIT/SIPI trampoline) is added on
 * top of this state; see smp.h for the model and its limits. */
#include "smp.h"
#include "apic.h"
#include "kernel.h"

static percpu_t g_percpu[SMP_MAX_CPUS];
static int g_online = 1;
static const char *g_skip_reason = "not-initialised";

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
    int idx = smp_current_index();
    g_percpu[idx].timer_ticks++;
}

/* Bring-up lands in the next commit; until then SMP is a declared
 * skip and only the BSP is online. */
int smp_init(const acpi_info_t *info)
{
    (void)info;
    g_percpu[0].apic_id = apic_bsp_id();
    g_percpu[0].online = 1;
    g_online = 1;
    g_skip_reason = "bringup-pending";
    return 1;
}
int smp_ipi_ping_test(void) { return 0; }
int smp_work_test(void) { return 0; }
void smp_tlb_shootdown(uint64_t va) { (void)va; }
