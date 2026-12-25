/* 8259 PIC driver. See pic.h. */
#include "pic.h"
#include "hal.h"

#define PIC1_COMMAND 0x20
#define PIC1_DATA    0x21
#define PIC2_COMMAND 0xA0
#define PIC2_DATA    0xA1

#define PIC_EOI      0x20 /* OCW2: non-specific end of interrupt */
#define PIC_READ_ISR 0x0B /* OCW3: read in-service register */

#define ICW1_INIT    0x10
#define ICW1_ICW4    0x01
#define ICW4_8086    0x01

#define IRQ_OFFSET_MASTER 0x20
#define IRQ_OFFSET_SLAVE  0x28

/* Short delay for old hardware: write to the unused port 0x80. */
static void io_wait(void)
{
    hal_outb(0x80, 0);
}

void pic_remap(void)
{
    /* ICW1: start initialisation, ICW4 will follow. */
    hal_outb(PIC1_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();
    hal_outb(PIC2_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();

    /* ICW2: vector offsets. */
    hal_outb(PIC1_DATA, IRQ_OFFSET_MASTER);
    io_wait();
    hal_outb(PIC2_DATA, IRQ_OFFSET_SLAVE);
    io_wait();

    /* ICW3: cascade wiring — slave hangs off master IRQ2. */
    hal_outb(PIC1_DATA, 0x04); /* bitmask: IRQ2 has a slave */
    io_wait();
    hal_outb(PIC2_DATA, 0x02); /* cascade identity */
    io_wait();

    /* ICW4: 8086 mode, normal (manual) EOI. */
    hal_outb(PIC1_DATA, ICW4_8086);
    io_wait();
    hal_outb(PIC2_DATA, ICW4_8086);
    io_wait();

    /* Known starting masks: everything masked except the cascade. */
    hal_outb(PIC1_DATA, 0xFB);
    hal_outb(PIC2_DATA, 0xFF);
}

void pic_eoi(uint8_t irq)
{
    if (irq >= 16)
        return;
    if (irq >= 8)
        hal_outb(PIC2_COMMAND, PIC_EOI);
    hal_outb(PIC1_COMMAND, PIC_EOI);
}

void pic_mask(uint8_t irq)
{
    if (irq >= 16)
        return;
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    uint8_t mask = hal_inb(port);
    hal_outb(port, (uint8_t)(mask | (1u << (irq & 7))));
}

void pic_unmask(uint8_t irq)
{
    if (irq >= 16)
        return;
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    uint8_t mask = hal_inb(port);
    hal_outb(port, (uint8_t)(mask & ~(1u << (irq & 7))));
}

int pic_is_spurious(uint8_t irq)
{
    uint16_t port = irq < 8 ? PIC1_COMMAND : PIC2_COMMAND;
    hal_outb(port, PIC_READ_ISR);
    uint8_t isr = hal_inb(port);
    return (isr & (1u << (irq & 7))) == 0;
}

void pic_mask_all(void)
{
    hal_outb(PIC1_DATA, 0xFF);
    hal_outb(PIC2_DATA, 0xFF);
}
