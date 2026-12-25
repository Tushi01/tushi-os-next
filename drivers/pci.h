/* PCI configuration space access (legacy mechanism #1: 0xCF8/0xCFC)
 * and device enumeration. No ECAM/MMCONFIG yet: config access works on
 * any x86-64 machine, including QEMU q35, without ACPI MCFG parsing.
 *
 * Enumeration is a brute-force scan of all buses/devices/functions
 * (256 x 32 x 8 worst case, functions > 0 only on multi-function
 * devices). That is slow-ish but simple and finds devices behind
 * bridges without bridge recursion; it runs once at boot. */
#ifndef TUSHI_DRIVERS_PCI_H
#define TUSHI_DRIVERS_PCI_H

#include <stdint.h>

typedef struct {
    uint8_t bus, dev, fn;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if, revision;
    uint8_t irq_line;
    uint32_t bar[6]; /* raw BAR values; bar[2..5] are 0 for header type 1 */
} pci_device_t;

/* Raw config-space access. `off` is a byte offset in [0, 256); the
 * 16/8-bit variants extract/insert the right lane. Writes use sized
 * port I/O so neighbouring registers (e.g. the write-1-to-clear status
 * half next to the command register) are not disturbed. */
uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint32_t value);
uint16_t pci_config_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_config_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                        uint16_t value);
uint8_t pci_config_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_config_write8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                       uint8_t value);

/* Scan all of PCI space, storing up to `max` devices in `out`.
 * Returns the number stored (scanning stops when `out` is full, so a
 * return value == max may mean truncation), or -1 on bad arguments. */
int pci_scan(pci_device_t *out, int max);

/* Decoded base address register. */
typedef struct {
    int is_io;        /* 1: I/O port space, 0: memory space */
    int is_64;        /* memory BAR occupying two config dwords */
    int prefetchable; /* memory BAR prefetchable bit */
    uint64_t addr;    /* base address (port number for I/O BARs) */
} pci_bar_t;

/* Pure decode of a raw BAR. `bar_hi` is the following config dword and
 * is only used for 64-bit memory BARs. Returns 0 on success, -1 if the
 * BAR is unimplemented (bar_lo == 0), has a reserved memory type, or
 * `out` is NULL. An implemented-but-unassigned BAR decodes to addr 0. */
int pci_bar_decode(uint32_t bar_lo, uint32_t bar_hi, pci_bar_t *out);

/* Set command-register bits: I/O space, memory space, bus mastering
 * (DMA). Preserves all other command bits. NULL is a no-op. */
void pci_enable_bus_master(const pci_device_t *dev);

#endif /* TUSHI_DRIVERS_PCI_H */
