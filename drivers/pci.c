/* PCI legacy config mechanism #1 (0xCF8 address / 0xCFC data). */
#include "pci.h"
#include "hal.h"

#define PCI_CONFIG_ADDRESS 0xCF8u
#define PCI_CONFIG_DATA    0xCFCu

#define PCI_REG_VENDOR_ID   0x00u
#define PCI_REG_COMMAND     0x04u
#define PCI_REG_REVISION_ID 0x08u /* revision, prog-if, subclass, class */
#define PCI_REG_HEADER_TYPE 0x0Eu
#define PCI_REG_BAR0        0x10u
#define PCI_REG_IRQ_LINE    0x3Cu

#define PCI_COMMAND_IO_SPACE     (1u << 0)
#define PCI_COMMAND_MEMORY_SPACE (1u << 1)
#define PCI_COMMAND_BUS_MASTER   (1u << 2)

static void pci_select(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t addr = 0x80000000u
                  | ((uint32_t)bus << 16)
                  | ((uint32_t)(dev & 0x1Fu) << 11)
                  | ((uint32_t)(fn & 0x07u) << 8)
                  | (uint32_t)(off & 0xFCu);
    hal_outl((uint16_t)PCI_CONFIG_ADDRESS, addr);
}

uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    pci_select(bus, dev, fn, off);
    return hal_inl((uint16_t)PCI_CONFIG_DATA);
}

void pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint32_t value)
{
    pci_select(bus, dev, fn, off);
    hal_outl((uint16_t)PCI_CONFIG_DATA, value);
}

uint16_t pci_config_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t v = pci_config_read32(bus, dev, fn, off);
    return (uint16_t)(v >> ((off & 0x02u) * 8u));
}

void pci_config_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint16_t value)
{
    pci_select(bus, dev, fn, off);
    hal_outw((uint16_t)(PCI_CONFIG_DATA + (off & 0x02u)), value);
}

uint8_t pci_config_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t v = pci_config_read32(bus, dev, fn, off);
    return (uint8_t)(v >> ((off & 0x03u) * 8u));
}

void pci_config_write8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                       uint8_t value)
{
    pci_select(bus, dev, fn, off);
    hal_outb((uint16_t)(PCI_CONFIG_DATA + (off & 0x03u)), value);
}

int pci_bar_decode(uint32_t bar_lo, uint32_t bar_hi, pci_bar_t *out)
{
    if (out == 0)
        return -1;
    out->is_io = 0;
    out->is_64 = 0;
    out->prefetchable = 0;
    out->addr = 0;

    if (bar_lo == 0)
        return -1; /* unimplemented BAR */

    if (bar_lo & 0x1u) {
        out->is_io = 1;
        out->addr = (uint64_t)(bar_lo & ~0x3u);
        return 0;
    }

    /* Memory BAR: bits 2:1 type (0 = 32-bit anywhere, 1 = 32-bit
     * below 1 MiB, 2 = 64-bit, 3 reserved), bit 3 prefetchable. */
    uint32_t type = (bar_lo >> 1) & 0x3u;
    if (type == 3u)
        return -1;
    out->prefetchable = (bar_lo & 0x8u) != 0;
    out->addr = (uint64_t)(bar_lo & ~0xFu);
    if (type == 2u) {
        out->is_64 = 1;
        out->addr |= (uint64_t)bar_hi << 32;
    }
    return 0;
}

void pci_enable_bus_master(const pci_device_t *dev)
{
    if (dev == 0)
        return;
    uint16_t cmd = pci_config_read16(dev->bus, dev->dev, dev->fn,
                                     (uint8_t)PCI_REG_COMMAND);
    /* INTx-disable (bit 10): polling drivers must not leave a
     * level-triggered line asserted for a later IRQ user. */
    cmd = (uint16_t)(cmd | PCI_COMMAND_IO_SPACE | PCI_COMMAND_MEMORY_SPACE
                         | PCI_COMMAND_BUS_MASTER | (1u << 10));
    pci_config_write16(dev->bus, dev->dev, dev->fn,
                       (uint8_t)PCI_REG_COMMAND, cmd);
}

static void pci_fill(pci_device_t *d, uint8_t bus, uint8_t dev, uint8_t fn,
                     uint32_t vendor_device)
{
    d->bus = bus;
    d->dev = dev;
    d->fn = fn;
    d->vendor = (uint16_t)(vendor_device & 0xFFFFu);
    d->device = (uint16_t)(vendor_device >> 16);

    uint32_t class_rev = pci_config_read32(bus, dev, fn,
                                           (uint8_t)PCI_REG_REVISION_ID);
    d->revision = (uint8_t)(class_rev & 0xFFu);
    d->prog_if = (uint8_t)((class_rev >> 8) & 0xFFu);
    d->subclass = (uint8_t)((class_rev >> 16) & 0xFFu);
    d->class_code = (uint8_t)((class_rev >> 24) & 0xFFu);

    d->irq_line = pci_config_read8(bus, dev, fn, (uint8_t)PCI_REG_IRQ_LINE);

    /* Header type 1 (bridge) has only two BARs; the following dwords
     * are bridge registers, not BARs, so leave them zero. */
    uint8_t header_type = (uint8_t)(pci_config_read8(
        bus, dev, fn, (uint8_t)PCI_REG_HEADER_TYPE) & 0x7Fu);
    int nbars = (header_type == 0) ? 6 : 2;
    for (int i = 0; i < 6; i++)
        d->bar[i] = (i < nbars)
            ? pci_config_read32(bus, dev, fn,
                                (uint8_t)(PCI_REG_BAR0 + 4u * (uint32_t)i))
            : 0;
}

int pci_scan(pci_device_t *out, int max)
{
    if (out == 0 || max <= 0)
        return -1;

    int count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            uint32_t vd = pci_config_read32((uint8_t)bus, (uint8_t)dev, 0,
                                            (uint8_t)PCI_REG_VENDOR_ID);
            if ((vd & 0xFFFFu) == 0xFFFFu)
                continue; /* nothing here */
            pci_fill(&out[count], (uint8_t)bus, (uint8_t)dev, 0, vd);
            if (++count == max)
                return count;

            uint8_t header_type = pci_config_read8(
                (uint8_t)bus, (uint8_t)dev, 0, (uint8_t)PCI_REG_HEADER_TYPE);
            if ((header_type & 0x80u) == 0)
                continue; /* single-function device */
            for (int fn = 1; fn < 8; fn++) {
                vd = pci_config_read32((uint8_t)bus, (uint8_t)dev,
                                       (uint8_t)fn,
                                       (uint8_t)PCI_REG_VENDOR_ID);
                if ((vd & 0xFFFFu) == 0xFFFFu)
                    continue;
                pci_fill(&out[count], (uint8_t)bus, (uint8_t)dev,
                         (uint8_t)fn, vd);
                if (++count == max)
                    return count;
            }
        }
    }
    return count;
}
