/* Tushi OS NEXT UEFI bootloader (BOOTX64.EFI).
 *
 * Loads \kernel.elf from the EFI System Partition it was started from,
 * maps its PT_LOAD segments at their physical addresses, collects the GOP
 * framebuffer, ACPI RSDP and UEFI memory map, exits boot services and
 * jumps to the kernel entry with a tushi_boot_info pointer in RDI
 * (System V AMD64 convention, ADR-005).
 *
 * Segments are copied into pages allocated as EfiLoaderCode at their
 * paddr; the kernel is linked higher-half (vaddr != paddr, M2) so we
 * jump to the entry's physical address and the kernel switches to its
 * own page tables. Per-segment W^X is applied by the kernel (M2).
 * No Secure Boot verification yet.
 *
 * Recovery path: if kernel.elf is missing or invalid, the bootloader
 * prints the error on the UEFI console and COM1, then stalls in a
 * controlled loop (no jump into the void). See docs/BOOT.md. */
#include "uefi.h"
#include "elf.h"
#include "tushi/boot_info.h"

/* Compiler runtime helpers (freestanding). */
void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

/* --- COM1 serial (for headless logs and the automated boot test) --- */
static inline void outb(uint16_t port, uint8_t v)
{
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static void serial_init(void)
{
    outb(0x3f9, 0x00);
    outb(0x3fb, 0x80);
    outb(0x3f8, 0x01); /* divisor 1 = 115200 */
    outb(0x3f9, 0x00);
    outb(0x3fb, 0x03); /* 8N1 */
    outb(0x3fc, 0x03);
}
static void serial_putc(char c)
{
    /* Bounded wait: a missing/dead UART must not hang the boot. */
    for (int i = 0; i < 100000 && (inb(0x3fd) & 0x20) == 0; i++) { }
    outb(0x3f8, (uint8_t)c);
}
static void serial_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s++);
    }
}

/* Pin the UEFI struct offsets we depend on (UEFI spec layouts). */
_Static_assert(__builtin_offsetof(efi_system_table, con_out) == 64, "ConOut");
_Static_assert(__builtin_offsetof(efi_system_table, boot_services) == 96, "BS");
_Static_assert(__builtin_offsetof(efi_boot_services, allocate_pages) == 40, "AllocPages");
_Static_assert(__builtin_offsetof(efi_boot_services, get_memory_map) == 56, "GetMemoryMap");
_Static_assert(__builtin_offsetof(efi_boot_services, allocate_pool) == 64, "AllocPool");
_Static_assert(__builtin_offsetof(efi_boot_services, handle_protocol) == 152, "HandleProtocol");
_Static_assert(__builtin_offsetof(efi_boot_services, exit_boot_services) == 232, "EBS");
_Static_assert(__builtin_offsetof(efi_boot_services, locate_protocol) == 320, "LocateProtocol");
_Static_assert(__builtin_offsetof(efi_loaded_image, device_handle) == 24, "DeviceHandle");
_Static_assert(__builtin_offsetof(efi_file, read) == 32, "FileRead");
_Static_assert(__builtin_offsetof(efi_file, get_info) == 64, "FileGetInfo");
_Static_assert(__builtin_offsetof(efi_file_info, file_size) == 8, "FileSize");
_Static_assert(__builtin_offsetof(efi_gop, mode) == 24, "GopMode");
_Static_assert(__builtin_offsetof(efi_gop_mode, frame_buffer_base) == 24, "FbBase");
_Static_assert(__builtin_offsetof(efi_gop_mode_info, pixels_per_scan_line) == 32, "Stride");

static efi_system_table *g_st;

static void console_puts(const efi_char16 *s)
{
    if (g_st && g_st->con_out)
        g_st->con_out->output_string(g_st->con_out, s);
}

/* Controlled stop: report, then halt. Never return into firmware with a
 * half-loaded kernel, never jump anywhere. */
static _Noreturn void boot_fail(const char *marker, const efi_char16 *msg)
{
    serial_puts("TUSHI-NEXT-ERROR ");
    serial_puts(marker);
    serial_puts("\n");
    console_puts(L"Tushi OS NEXT bootloader error: ");
    console_puts(msg);
    console_puts(L"\r\nRecovery: check that kernel.elf exists on the ESP "
                 L"and is a valid x86-64 ELF. System halted.\r\n");
    for (;;)
        __asm__ volatile("cli; hlt");
}

static uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1) & ~(a - 1);
}

efi_status efi_main(efi_handle image, efi_system_table *st)
{
    g_st = st;
    efi_boot_services *bs = st->boot_services;
    serial_init();
    serial_puts("[boot] Tushi OS NEXT bootloader starting\n");
    console_puts(L"Tushi OS NEXT bootloader\r\n");

    /* --- Locate ourselves and the ESP we were loaded from --- */
    efi_loaded_image *loaded = NULL;
    if (EFI_ERROR(bs->handle_protocol(image, &EFI_LOADED_IMAGE_GUID,
                                      (void **)&loaded)))
        boot_fail("loaded-image", L"LoadedImage protocol unavailable");
    /* The LoadedImage DeviceHandle is the disk, not necessarily the ESP
     * partition, so enumerate every Simple File System volume and use
     * the first one that contains \kernel.elf. */
    /* Firmware may not have connected the partition/filesystem drivers
     * for our boot disk yet; ask it to, recursively. */
    bs->connect_controller(loaded->device_handle, NULL, NULL, 1);
    uint64_t no_handles = 0;
    efi_handle *handles = NULL;
    efi_status lhb = bs->locate_handle_buffer(EFI_BY_PROTOCOL,
                                              &EFI_SIMPLE_FS_GUID, NULL,
                                              &no_handles, &handles);
    if (EFI_ERROR(lhb) || no_handles == 0)
        boot_fail("simple-fs", L"no Simple File System volume found");

    efi_file *kf = NULL;
    efi_file *root = NULL;
    for (uint64_t i = 0; i < no_handles && !kf; i++) {
        efi_simple_file_system *fs = NULL;
        if (EFI_ERROR(bs->handle_protocol(handles[i], &EFI_SIMPLE_FS_GUID,
                                          (void **)&fs)))
            continue;
        efi_file *vol = NULL;
        if (EFI_ERROR(fs->open_volume(fs, &vol)))
            continue;
        if (EFI_ERROR(vol->open(vol, &kf, L"\\kernel.elf",
                                EFI_FILE_MODE_READ, 0))) {
            vol->close(vol);
            kf = NULL;
            continue;
        }
        root = vol;
    }
    if (!kf)
        boot_fail("kernel-missing", L"kernel.elf not found on any ESP volume");
    uint8_t info_buf[512];
    uint64_t info_size = sizeof(info_buf);
    if (EFI_ERROR(kf->get_info(kf, &EFI_FILE_INFO_GUID, &info_size, info_buf)))
        boot_fail("kernel-info", L"cannot stat kernel.elf");
    uint64_t file_size = ((efi_file_info *)info_buf)->file_size;
    if (file_size == 0 || file_size > 64ULL * 1024 * 1024)
        boot_fail("kernel-size", L"kernel.elf has an implausible size");
    uint8_t *img = NULL;
    if (EFI_ERROR(bs->allocate_pool(EFI_LOADER_DATA, file_size, (void **)&img)))
        boot_fail("kernel-alloc", L"out of memory reading kernel.elf");
    uint64_t read_size = file_size;
    if (EFI_ERROR(kf->read(kf, &read_size, img)) || read_size != file_size)
        boot_fail("kernel-read", L"short read on kernel.elf");
    kf->close(kf);
    root->close(root);

    /* --- Validate ELF and map PT_LOAD segments --- */
    uint64_t entry = 0, entry_phys = 0, lo = 0, hi = 0;
    if (elf64_validate_ex(img, file_size, &entry, &entry_phys, &lo, &hi) !=
        ELF_OK)
        boot_fail("kernel-invalid", L"kernel.elf is not a valid x86-64 ELF");
    /* The kernel entry trampoline assumes this exact layout (ADR-006);
     * a mismatched kernel.elf gets a controlled error, not a crash. */
    if (lo != 0x100000 || hi - lo >= 2ULL * 1024 * 1024 ||
        entry != 0xFFFFFFFF80000000ULL)
        boot_fail("kernel-layout",
                  L"kernel.elf layout does not match Tushi OS NEXT M2");
    uint64_t alloc_base = lo & ~0xfffULL;
    uint64_t alloc_pages = (align_up(hi, 4096) - alloc_base) / 4096;
    efi_physical_address dest = alloc_base;
    if (EFI_ERROR(bs->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_CODE,
                                     alloc_pages, &dest)))
        boot_fail("kernel-map", L"cannot allocate kernel load address");
    memset((void *)(uintptr_t)alloc_base, 0, alloc_pages * 4096);
    const elf64_ehdr *eh = (const elf64_ehdr *)img;
    for (uint16_t i = 0; i < eh->phnum; i++) {
        const elf64_phdr *ph = elf64_phdr_at(img, i);
        if (ph->type != ELF_PT_LOAD || ph->filesz == 0) continue;
        memcpy((void *)(uintptr_t)ph->paddr, img + ph->offset, ph->filesz);
    }
    serial_puts("[boot] kernel.elf loaded\n");

    /* --- GOP framebuffer (optional but expected) --- */
    tushi_boot_info *info = NULL;
    if (EFI_ERROR(bs->allocate_pool(EFI_LOADER_DATA, sizeof(*info),
                                    (void **)&info)))
        boot_fail("bootinfo-alloc", L"out of memory for boot info");
    memset(info, 0, sizeof(*info));
    info->magic = TUSHI_BOOT_MAGIC;
    info->version = TUSHI_BOOT_VERSION;
    info->struct_size = sizeof(*info);
    info->kernel_base = alloc_base;
    info->kernel_size = alloc_pages * 4096;
    info->kernel_entry = entry;

    efi_gop *gop = NULL;
    if (!EFI_ERROR(bs->locate_protocol(&EFI_GOP_GUID, NULL, (void **)&gop)) &&
        gop->mode && gop->mode->info &&
        gop->mode->info->pixels_per_scan_line >=
            gop->mode->info->horizontal_resolution &&
        gop->mode->info->horizontal_resolution >= 320 &&
        gop->mode->info->horizontal_resolution <= 16384 &&
        gop->mode->info->vertical_resolution >= 200 &&
        gop->mode->info->vertical_resolution <= 16384 &&
        gop->mode->frame_buffer_size >=
            (uint64_t)gop->mode->info->pixels_per_scan_line *
                gop->mode->info->vertical_resolution * 4) {
        info->fb_base = gop->mode->frame_buffer_base;
        info->fb_size = gop->mode->frame_buffer_size;
        info->fb_width = gop->mode->info->horizontal_resolution;
        info->fb_height = gop->mode->info->vertical_resolution;
        info->fb_stride = gop->mode->info->pixels_per_scan_line;
        info->fb_pixel_format = gop->mode->info->pixel_format;
    } else {
        serial_puts("[boot] WARNING no GOP framebuffer\n");
    }

    /* --- ACPI RSDP from the configuration table (2.0 preferred) --- */
    for (uint64_t i = 0; i < st->number_of_table_entries; i++) {
        const efi_guid *g = &st->configuration_table[i].vendor_guid;
        if (efi_guid_equal(g, &EFI_ACPI20_TABLE_GUID)) {
            info->acpi_rsdp =
                (uint64_t)(uintptr_t)st->configuration_table[i].vendor_table;
            break;
        }
        if (efi_guid_equal(g, &EFI_ACPI10_TABLE_GUID) && !info->acpi_rsdp)
            info->acpi_rsdp =
                (uint64_t)(uintptr_t)st->configuration_table[i].vendor_table;
    }

    /* --- Kernel stack: 64 KiB of loader data --- */
    efi_physical_address stack = 0;
    if (EFI_ERROR(bs->allocate_pages(EFI_ALLOCATE_ANY_PAGES, EFI_LOADER_DATA,
                                     16, &stack)))
        boot_fail("stack-alloc", L"out of memory for kernel stack");
    info->stack_top = stack + 16 * 4096;

    /* --- Memory map + ExitBootServices with map-key retry --- */
    uint64_t map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_version = 0;
    bs->get_memory_map(&map_size, NULL, &map_key, &desc_size, &desc_version);
    map_size += 8 * desc_size; /* slack: allocations below may split regions */
    void *map = NULL;
    if (EFI_ERROR(bs->allocate_pool(EFI_LOADER_DATA, map_size, &map)))
        boot_fail("memmap-alloc", L"out of memory for memory map");

    serial_puts("[boot] exiting boot services, jumping to kernel\n");
    for (int attempt = 0; attempt < 4; attempt++) {
        uint64_t cur_size = map_size;
        if (EFI_ERROR(bs->get_memory_map(&cur_size, map, &map_key, &desc_size,
                                         &desc_version)))
            boot_fail("memmap", L"GetMemoryMap failed");
        info->memmap_addr = (uint64_t)(uintptr_t)map;
        info->memmap_size = cur_size;
        info->memmap_desc_size = desc_size;
        info->memmap_desc_version = desc_version;
        if (!EFI_ERROR(bs->exit_boot_services(image, map_key)))
            goto exited;
        /* Map key stale: loop re-reads the map. No allocation in between. */
    }
    boot_fail("exit-boot-services", L"ExitBootServices failed repeatedly");

exited:
    /* Firmware boot services are gone. Mask interrupts first: the IDT
     * still belongs to firmware whose handlers no longer exist.
     * Then switch to the kernel stack and JUMP (not call) to the entry
     * point so RSP is 16-byte aligned in _start and its call to
     * kernel_main satisfies the System V ABI. RDI = boot info.
     * Registers are pinned so the sequence cannot clobber its inputs. */
    __asm__ volatile("cli");
    register uint64_t r_stack __asm__("rax") = info->stack_top;
    register uint64_t r_info __asm__("rdi") = (uint64_t)(uintptr_t)info;
    register uint64_t r_entry __asm__("rbx") = entry_phys;
    __asm__ volatile(
        "mov %%rax, %%rsp\n\t"
        "and $-16, %%rsp\n\t"
        "xor %%rbp, %%rbp\n\t"
        "jmp *%%rbx\n\t"
        :
        : "r"(r_stack), "r"(r_info), "r"(r_entry)
        : "memory");
    __builtin_unreachable();
}
