/* Hardware detection report (M11 fase 4): CPUID vendor/brand/
 * family-model, RAM, ACPI/MADT CPU counts, interrupt mode, GOP
 * resolution and the PCI device list with the driver that binds
 * each device (or "none"/"planned" honestly). Filled from real
 * probes only; used by the HWREPORT boot marker and the shell
 * `hwinfo` command via TUSHI_SYS_HWINFO. */
#ifndef TUSHI_KERNEL_HWINFO_H
#define TUSHI_KERNEL_HWINFO_H

#include "tushi/syscall.h"

void hwinfo_fill(tushi_hwinfo_t *out);

#endif
