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
 * A/B slots (M10) + trial boot (M11, ADR-011): \tushi.cfg holds
 * the COMMITTED slot ("slot=a" / "slot=b", default A). An update
 * writes the other slot plus \trial.cfg ("trial=b", "tries=N",
 * "version=V"); the trial slot boots with the attempt counter
 * incremented and persisted BEFORE the jump. The kernel confirms
 * only after the desktop is up (updater confirm: committed slot
 * flips, trial cleared, version committed). After 3 unconfirmed
 * attempts the bootloader clears the trial and rolls back to the
 * committed slot (TRIAL-ROLLBACK). Every slot kernel must carry a
 * detached Ed25519 signature (\kernel.sig / \kernelb.sig, domain
 * "TUSHI-KERNEL-V1") verified against the embedded public key
 * (published TEST key until provisioning, crypto/update_key.h);
 * a missing/invalid signature rejects the slot. If the selected
 * slot is missing/invalid the other slot is tried (RECOVERY-OK).
 * If both fail, controlled stall, never a jump into the void. */
#include "uefi.h"
#include "elf.h"
#include "tushi/boot_info.h"
#include "ed25519.h"
#include "update_key.h"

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
static void serial_putu(uint32_t v)
{
    char buf[12];
    int i = 0;
    if (v == 0)
        buf[i++] = '0';
    while (v) {
        buf[i++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (i)
        serial_putc(buf[--i]);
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

/* Read a small ESP text file; returns byte count or -1. */
static int read_small(efi_file *root, const efi_char16 *path,
                      char *buf, uint64_t cap)
{
    efi_file *f = NULL;
    if (EFI_ERROR(root->open(root, &f, path, EFI_FILE_MODE_READ, 0)))
        return -1;
    uint64_t n = cap - 1;
    int ok = !EFI_ERROR(f->read(f, &n, buf));
    f->close(f);
    if (!ok)
        return -1;
    buf[n] = 0;
    return (int)n;
}

/* Overwrite a small ESP text file (create if needed). The content
 * is shorter than any previous trial.cfg we accept, but a stale
 * tail would break the strict parser, so delete first. */
static int write_small(efi_file *root, const efi_char16 *path,
                       const char *text, uint64_t len)
{
    efi_file *f = NULL;
    if (!EFI_ERROR(root->open(root, &f, path,
                              EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
                              0))) {
        if (!EFI_ERROR(f->delete_(f)))
            f = NULL; /* delete closes the handle */
        else {
            f->close(f);
            f = NULL;
        }
    }
    if (EFI_ERROR(root->open(root, &f, path,
                             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE |
                                 EFI_FILE_MODE_CREATE, 0)))
        return -1;
    uint64_t n = len;
    int ok = !EFI_ERROR(f->write(f, &n, text)) && n == len;
    if (ok)
        f->flush(f);
    f->close(f);
    return ok ? 0 : -1;
}

static int parse_uint(const char *s, int len, int *pos, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;
    while (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') {
        v = v * 10 + (uint32_t)(s[*pos] - '0');
        if (v > 1000000u)
            return -1;
        (*pos)++;
        digits++;
    }
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

static int expect_lit(const char *s, int len, int *pos, const char *lit)
{
    for (int i = 0; lit[i]; i++) {
        if (*pos >= len || s[*pos] != lit[i])
            return -1;
        (*pos)++;
    }
    return 0;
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

    /* Find the ESP volume: first SimpleFS volume containing a Tushi
     * kernel slot or config. */
    efi_file *root = NULL;
    for (uint64_t i = 0; i < no_handles && !root; i++) {
        efi_simple_file_system *fs = NULL;
        if (EFI_ERROR(bs->handle_protocol(handles[i], &EFI_SIMPLE_FS_GUID,
                                          (void **)&fs)))
            continue;
        efi_file *vol = NULL;
        if (EFI_ERROR(fs->open_volume(fs, &vol)))
            continue;
        static const efi_char16 *probes[3] = {
            L"\\kernel.elf", L"\\kernelb.elf", L"\\tushi.cfg"
        };
        for (int j = 0; j < 3 && !root; j++) {
            efi_file *probe = NULL;
            if (!EFI_ERROR(vol->open(vol, &probe, probes[j],
                                     EFI_FILE_MODE_READ, 0))) {
                probe->close(probe);
                root = vol;
            }
        }
        if (!root)
            vol->close(vol);
    }
    if (!root)
        boot_fail("kernel-missing", L"kernel.elf not found on any ESP volume");

    /* Self-test gate (M11 F4): \SELFTEST on the ESP marks a
     * live/test image. Installed ESPs never carry it, so the
     * kernel self-tests (M3-M6, M9 destructive) never run on an
     * installed system. */
    int selftest_gate = 0;
    {
        efi_file *gate = NULL;
        if (!EFI_ERROR(root->open(root, &gate, L"\\SELFTEST",
                                  EFI_FILE_MODE_READ, 0))) {
            selftest_gate = 1;
            gate->close(gate);
            serial_puts("[boot] selftest gate present (live/test)\n");
        }
    }

    /* \NOAPIC on the ESP forces the kernel PIC+PIT fallback
     * (M11 fase 4): test hook and real-hardware recovery lever if
     * a machine's MADT/APIC misbehaves. */
    int noapic = 0;
    {
        efi_file *gate = NULL;
        if (!EFI_ERROR(root->open(root, &gate, L"\\NOAPIC",
                                  EFI_FILE_MODE_READ, 0))) {
            noapic = 1;
            gate->close(gate);
            serial_puts("[boot] NOAPIC present (PIC+PIT forced)\n");
        }
    }

    /* \video.cfg on the ESP: "WIDTHxHEIGHT\n" requests a GOP mode
     * (M11 fase 4 multi-resolution). Strict parse, sane bounds;
     * absent/invalid = firmware default mode. If the firmware does
     * not offer the mode, boot continues at the default and says
     * so (GOP-MODE-UNAVAILABLE), never a black screen by request. */
    uint32_t want_w = 0, want_h = 0;
    {
        char buf[32];
        int n = read_small(root, L"\\video.cfg", buf, sizeof(buf));
        if (n > 0) {
            int pos = 0;
            uint32_t w = 0, h = 0;
            if (parse_uint(buf, n, &pos, &w) == 0 && pos < n &&
                buf[pos] == 'x' && (++pos, parse_uint(buf, n, &pos,
                                                      &h) == 0) &&
                pos == n - 1 && buf[pos] == '\n' &&
                w >= 640 && w <= 3840 && h >= 480 && h <= 2160) {
                want_w = w;
                want_h = h;
            } else {
                serial_puts("[boot] video.cfg ignored (want WxH)\n");
            }
        }
    }

    /* Committed slot from \tushi.cfg (default A, strict parse). */
    int committed_b = 0;
    {
        char buf[64];
        int n = read_small(root, L"\\tushi.cfg", buf, sizeof(buf));
        if (n >= 6 && buf[0] == 's' && buf[1] == 'l' && buf[2] == 'o' &&
            buf[3] == 't' && buf[4] == '=' &&
            (buf[5] == 'a' || buf[5] == 'b') &&
            (n == 6 || (n == 7 && buf[6] == '\n') ||
             (n == 8 && buf[6] == '\r' && buf[7] == '\n')))
            committed_b = buf[5] == 'b';
        else if (n > 0)
            serial_puts("[boot] tushi.cfg not exact slot=a|b, using A\n");
    }

    /* Trial slot from \trial.cfg (M11): "trial=b\ntries=N\n
     * version=V\n". The attempt counter is incremented and
     * persisted BEFORE loading/jumping, so a kernel that panics
     * or hangs still consumes an attempt. After 3 unconfirmed
     * attempts: clear trial, roll back to the committed slot. */
    int want_b = committed_b;
    int trial_active = 0;
    uint32_t trial_tries = 0;
    {
        char buf[96];
        int n = read_small(root, L"\\trial.cfg", buf, sizeof(buf));
        int trial_b = -1;
        uint32_t tries = 0, version = 0;
        if (n > 0) {
            int pos = 0;
            if (expect_lit(buf, n, &pos, "trial=") == 0 && pos < n &&
                (buf[pos] == 'a' || buf[pos] == 'b')) {
                trial_b = buf[pos] == 'b';
                pos++;
                if (expect_lit(buf, n, &pos, "\ntries=") != 0 ||
                    parse_uint(buf, n, &pos, &tries) != 0 ||
                    expect_lit(buf, n, &pos, "\nversion=") != 0 ||
                    parse_uint(buf, n, &pos, &version) != 0 ||
                    pos != n - 1 || buf[pos] != '\n')
                    trial_b = -1;
            }
        }
        if (trial_b >= 0 && trial_b != committed_b) {
            if (tries >= 3) {
                serial_puts("TRIAL-ROLLBACK tries=3 slot=");
                serial_puts(committed_b ? "b\n" : "a\n");
                if (write_small(root, L"\\trial.cfg", "trial=none\n",
                                11) != 0)
                    serial_puts("[boot] WARNING trial.cfg clear failed\n");
                want_b = committed_b;
            } else {
                tries++;
                trial_active = 1;
                trial_tries = tries;
                want_b = trial_b;
                char out[96];
                int o = 0;
                const char *pre = "trial=";
                while (*pre) out[o++] = *pre++;
                out[o++] = trial_b ? 'b' : 'a';
                pre = "\ntries=";
                while (*pre) out[o++] = *pre++;
                out[o++] = (char)('0' + tries); /* tries is 1..3 */
                pre = "\nversion=";
                while (*pre) out[o++] = *pre++;
                char num[12];
                int ni = 0;
                uint32_t v = version;
                if (v == 0)
                    num[ni++] = '0';
                while (v) {
                    num[ni++] = (char)('0' + v % 10);
                    v /= 10;
                }
                while (ni)
                    out[o++] = num[--ni];
                out[o++] = '\n';
                if (write_small(root, L"\\trial.cfg", out,
                                (uint64_t)o) != 0) {
                    /* Fail closed (review): if the attempt counter
                     * cannot be persisted, booting the trial would
                     * give it unlimited attempts. Boot committed. */
                    serial_puts("TRIAL-PERSIST-FAIL slot=");
                    serial_puts(committed_b ? "b\n" : "a\n");
                    trial_active = 0;
                    want_b = committed_b;
                } else {
                serial_puts("TRIAL-BOOT slot=");
                serial_puts(trial_b ? "b" : "a");
                serial_puts(" tries=");
                char tc[2] = {(char)('0' + tries), 0};
                serial_puts(tc);
                serial_puts("\n");
                }
            }
        } else if (n > 0 && buf[0] != 0 &&
                   !(n == 11 && buf[6] == 'n')) {
            serial_puts("[boot] trial.cfg ignored (invalid or committed)\n");
        }
    }
    serial_puts(want_b ? "[boot] slot B selected\n"
                       : "[boot] slot A selected\n");

    /* Try selected slot, then the other (recovery). */
    uint8_t *img = NULL;
    uint64_t file_size = 0;
    int saw_invalid = 0, loaded_slot_b = want_b;
    for (int attempt = 0; attempt < 2 && !img; attempt++) {
        int slot_b = attempt == 0 ? want_b : !want_b;
        const efi_char16 *path = slot_b ? L"\\kernelb.elf" : L"\\kernel.elf";
        efi_file *kf = NULL;
        if (EFI_ERROR(root->open(root, &kf, path, EFI_FILE_MODE_READ, 0)))
            continue; /* missing slot: try the other */
        uint8_t info_buf[512];
        uint64_t info_size = sizeof(info_buf);
        uint64_t size = 0;
        uint8_t *candidate = NULL;
        if (!EFI_ERROR(kf->get_info(kf, &EFI_FILE_INFO_GUID, &info_size,
                                    info_buf)))
            size = ((efi_file_info *)info_buf)->file_size;
        if (size == 0 || size > 64ULL * 1024 * 1024) {
            saw_invalid = 1;
            kf->close(kf);
            continue;
        }
        if (EFI_ERROR(bs->allocate_pool(EFI_LOADER_DATA, size,
                                        (void **)&candidate))) {
            kf->close(kf);
            boot_fail("kernel-alloc", L"out of memory reading kernel");
        }
        uint64_t read_size = size;
        int read_ok = !EFI_ERROR(kf->read(kf, &read_size, candidate)) &&
                      read_size == size;
        kf->close(kf);
        if (!read_ok) {
            saw_invalid = 1;
            continue;
        }
        uint64_t e = 0, ep = 0, lo = 0, hi = 0;
        if (elf64_validate_ex(candidate, size, &e, &ep, &lo, &hi) !=
                ELF_OK ||
            lo != 0x100000 || hi - lo >= 8ULL * 1024 * 1024 ||
            e != 0xFFFFFFFF80000000ULL) {
            saw_invalid = 1;
            continue; /* invalid slot: recovery tries the other */
        }
        /* Detached Ed25519 kernel signature (M11): an unsigned or
         * tampered kernel on the ESP never runs, even if Secure
         * Boot authenticated this bootloader. */
        {
            const efi_char16 *sig_path = slot_b ? L"\\kernelb.sig"
                                                : L"\\kernel.sig";
            uint8_t sig[64];
            efi_file *sf = NULL;
            int sig_ok = 0;
            if (!EFI_ERROR(root->open(root, &sf, sig_path,
                                      EFI_FILE_MODE_READ, 0))) {
                uint64_t sn = sizeof(sig);
                sig_ok = !EFI_ERROR(sf->read(sf, &sn, sig)) &&
                         sn == sizeof(sig);
                sf->close(sf);
            }
            if (sig_ok) {
                static const char domain[16] = "TUSHI-KERNEL-V1";
                ed25519_part_t parts[2] = {
                    {(const uint8_t *)domain, 16},
                    {candidate, size},
                };
                sig_ok = ed25519_verify_parts(TUSHI_UPDATE_PUBKEY, sig,
                                              parts, 2) == 0;
            }
            if (!sig_ok) {
                serial_puts("KERNEL-SIG-REJECTED slot=");
                serial_puts(slot_b ? "b\n" : "a\n");
                saw_invalid = 1;
                continue;
            }
            serial_puts("KERNEL-SIG-OK slot=");
            serial_puts(slot_b ? "b\n" : "a\n");
        }
        img = candidate;
        file_size = size;
        loaded_slot_b = slot_b;
        if (attempt == 1)
            serial_puts("RECOVERY-OK\n");
    }
    root->close(root);
    if (!img) {
        if (saw_invalid)
            boot_fail("kernel-invalid",
                      L"kernel slots present but not valid x86-64 ELF");
        boot_fail("kernel-missing", L"kernel.elf not found on any ESP volume");
    }
    serial_puts(loaded_slot_b ? "[boot] kernel slot B loaded\n"
                              : "[boot] kernel slot A loaded\n");

    /* --- Validate ELF and map PT_LOAD segments --- */
    uint64_t entry = 0, entry_phys = 0, lo = 0, hi = 0;
    if (elf64_validate_ex(img, file_size, &entry, &entry_phys, &lo, &hi) !=
        ELF_OK)
        boot_fail("kernel-invalid", L"kernel slot failed revalidation");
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
    serial_puts("[boot] kernel image mapped\n");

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
    info->boot_flags = (selftest_gate ? TUSHI_BOOT_FLAG_SELFTEST : 0) |
                       (noapic ? TUSHI_BOOT_FLAG_NOAPIC : 0) |
                       (loaded_slot_b ? TUSHI_BOOT_FLAG_SLOT_B : 0) |
                       (trial_active && loaded_slot_b == want_b
                            ? TUSHI_BOOT_FLAG_TRIAL |
                                  (trial_tries
                                   << TUSHI_BOOT_FLAG_TRIES_SHIFT)
                            : 0);

    efi_gop *gop = NULL;
    if (!EFI_ERROR(bs->locate_protocol(&EFI_GOP_GUID, NULL,
                                       (void **)&gop)) &&
        gop && want_w) {
        typedef efi_status (*gop_query_fn)(efi_gop *, uint32_t,
                                           uint64_t *,
                                           efi_gop_mode_info **);
        typedef efi_status (*gop_set_fn)(efi_gop *, uint32_t);
        gop_query_fn query = (gop_query_fn)gop->query_mode;
        gop_set_fn set_mode = (gop_set_fn)gop->set_mode;
        int done = 0;
        if (query && set_mode && gop->mode) {
            for (uint32_t m = 0; m <= gop->mode->max_mode && !done;
                 m++) {
                uint64_t sz = 0;
                efi_gop_mode_info *mi = NULL;
                if (EFI_ERROR(query(gop, m, &sz, &mi)) || !mi)
                    continue;
                int match = mi->horizontal_resolution == want_w &&
                            mi->vertical_resolution == want_h &&
                            mi->pixel_format <= 1; /* RGBX/BGRX */
                bs->free_pool(mi);
                if (match && !EFI_ERROR(set_mode(gop, m)))
                    done = 1;
            }
        }
        serial_puts(done ? "GOP-MODE " : "GOP-MODE-UNAVAILABLE ");
        serial_putu(want_w);
        serial_puts("x");
        serial_putu(want_h);
        serial_puts("\n");
    }
    if (gop &&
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
