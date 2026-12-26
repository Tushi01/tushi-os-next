/* 8254 PIT channel 0 driver. See pit.h. */
#include "pit.h"
#include "hal.h"
#include "idt.h"
#include "pic.h"
#include "apic.h"
#include "random.h"

#define PIT_CHANNEL0 0x40
#define PIT_COMMAND  0x43

/* 0x36: channel 0, low byte then high byte, mode 3 (square wave),
 * binary counting. */
#define PIT_CMD_CHANNEL0_MODE3 0x36

#define PIT_BASE_HZ 1193182u

static volatile uint64_t g_ticks;
static uint32_t g_hz;
static void (*g_tick_cb)(void);

void pit_set_tick_callback(void (*cb)(void))
{
    g_tick_cb = cb;
}

void pit_tick_isr(void)
{
    g_ticks++;
    random_irq_jitter(hal_rdtsc());
    if (g_tick_cb)
        g_tick_cb();
}

static void pit_irq_handler(regs_t *r)
{
    (void)r;
    pit_tick_isr();
}

void pit_init(uint32_t hz)
{
    uint32_t divisor;
    if (hz == 0) {
        divisor = 65535; /* slowest possible rate, ~18.2 Hz */
    } else {
        divisor = PIT_BASE_HZ / hz;
        if (divisor < 1)
            divisor = 1;
        if (divisor > 65535)
            divisor = 65535;
    }
    g_hz = hz;
    g_ticks = 0;

    hal_outb(PIT_COMMAND, PIT_CMD_CHANNEL0_MODE3);
    hal_outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFFu));
    hal_outb(PIT_CHANNEL0, (uint8_t)((divisor >> 8) & 0xFFu));

    irq_register(0, pit_irq_handler);
    irq_unmask(0);
}

uint64_t pit_ticks(void)
{
    return g_ticks;
}

uint32_t pit_hz(void)
{
    return g_hz;
}
