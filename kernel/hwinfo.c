/* Hardware detection report. See hwinfo.h. */
#include "hwinfo.h"
#include "acpi.h"
#include "apic.h"
#include "hal.h"
#include "kernel.h"
#include "pci.h"
#include "smp.h"

/* PCI scan is a brute-force config-space walk; cache it. Devices
 * do not hot-plug in this kernel (declared), so one scan is the
 * truth for the whole boot. */
static pci_device_t g_pci_cache[64];
static int g_pci_count = -1;

static void copy_str(char *dst, uint64_t cap, const char *src)
{
    uint64_t i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Driver that actually binds this device in this kernel, or an
 * honest none/planned label. Keep in sync with docs/HARDWARE.md. */
static const char *driver_for(const pci_device_t *d)
{
    if (d->vendor == 0x1AF4 &&
        (d->device == 0x1001 || d->device == 0x1042))
        return "virtio-blk";
    if (d->vendor == 0x1AF4 &&
        (d->device == 0x1000 || d->device == 0x1041))
        return "virtio-net";
    if (d->class_code == 0x01 && d->subclass == 0x06)
        return "ahci";
    if (d->class_code == 0x01 && d->subclass == 0x08)
        return "nvme";
    if (d->class_code == 0x0C && d->subclass == 0x03 &&
        d->prog_if == 0x00)
        return "uhci-hid";
    if (d->class_code == 0x0C && d->subclass == 0x03 &&
        d->prog_if == 0x30)
        return "xhci-planned";
    if (d->vendor == 0x8086 && d->device == 0x2415)
        return "ac97";
    if (d->class_code == 0x03)
        return "gop-fb";
    if (d->class_code == 0x06)
        return "bridge";
    return "none";
}

void hwinfo_fill(tushi_hwinfo_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t eax, ebx, ecx, edx;
    hal_cpuid(0, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_leaf = eax;
    uint32_t vendor[3] = {ebx, edx, ecx};
    memcpy(out->cpu_vendor, vendor, 12);
    out->cpu_vendor[12] = '\0';
    if (max_leaf >= 1) {
        hal_cpuid(1, 0, &eax, &ebx, &ecx, &edx);
        out->cpu_stepping = eax & 0xFu;
        uint32_t model = (eax >> 4) & 0xFu;
        uint32_t family = (eax >> 8) & 0xFu;
        if (family == 0xFu)
            family += (eax >> 20) & 0xFFu;
        if (family == 0x6u || family == 0xFu)
            model |= ((eax >> 16) & 0xFu) << 4;
        out->cpu_family = family;
        out->cpu_model = model;
    }
    hal_cpuid(0x80000000u, 0, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000004u) {
        uint32_t *brand = (uint32_t *)out->cpu_brand;
        for (uint32_t leaf = 0; leaf < 3; leaf++) {
            hal_cpuid(0x80000002u + leaf, 0, &eax, &ebx, &ecx, &edx);
            brand[leaf * 4 + 0] = eax;
            brand[leaf * 4 + 1] = ebx;
            brand[leaf * 4 + 2] = ecx;
            brand[leaf * 4 + 3] = edx;
        }
        out->cpu_brand[48] = '\0';
        /* Trim leading spaces some CPUs pad the brand with. */
        int start = 0;
        while (out->cpu_brand[start] == ' ')
            start++;
        if (start) {
            int i = 0;
            while (out->cpu_brand[start + i]) {
                out->cpu_brand[i] = out->cpu_brand[start + i];
                i++;
            }
            out->cpu_brand[i] = '\0';
        }
    } else {
        copy_str(out->cpu_brand, sizeof(out->cpu_brand), "unknown");
    }

    const acpi_info_t *ai = acpi_info();
    out->cpus_present = ai ? ai->cpu_present_count : 1;
    out->cpus_online = (uint32_t)smp_online_count();
    out->apic_mode = apic_active() ? 1u : 0u;
    out->ioapic_count = apic_ioapic_count();
    out->acpi_tables = ai ? ai->table_count : 0;
    out->ram_mib = g_ram_mib_pub;
    out->free_mib = frames_free_count() * 4096ULL / (1024 * 1024);
    out->fb_width = g_fb_ok ? g_fb.width : 0;
    out->fb_height = g_fb_ok ? g_fb.height : 0;

    if (g_pci_count < 0) {
        g_pci_count = pci_scan(g_pci_cache, 64);
        if (g_pci_count < 0)
            g_pci_count = 0;
    }
    out->pci_total = (uint32_t)g_pci_count;
    uint32_t n = out->pci_total;
    if (n > TUSHI_HWINFO_PCI_MAX)
        n = TUSHI_HWINFO_PCI_MAX;
    out->pci_count = n;
    for (uint32_t i = 0; i < n; i++) {
        const pci_device_t *d = &g_pci_cache[i];
        tushi_hw_pci_t *o = &out->pci[i];
        o->vendor = d->vendor;
        o->device = d->device;
        o->bus = d->bus;
        o->dev = d->dev;
        o->fn = d->fn;
        o->class_code = d->class_code;
        o->subclass = d->subclass;
        o->prog_if = d->prog_if;
        o->irq_line = d->irq_line;
        copy_str(o->driver, sizeof(o->driver), driver_for(d));
    }
}
