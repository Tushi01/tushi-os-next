/* Tushi Kernel — Milestone 1 entry.
 *
 * Validates the boot-info block, brings up COM1 logging, accounts the
 * UEFI memory map, draws the Tushi OS NEXT identity screen on the GOP
 * framebuffer, emits deterministic serial markers for the automated boot
 * test, then halts cleanly. GDT/IDT/PMM/VMM/scheduler are Milestone 2+. */
#include <stdint.h>
#include <stddef.h>
#include "tushi/boot_info.h"
#include "memmap.h"
#include "fb.h"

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

/* --- COM1 serial console, 115200 8N1 --- */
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
    outb(0x3f8, 0x01);
    outb(0x3f9, 0x00);
    outb(0x3fb, 0x03);
    outb(0x3fc, 0x03);
}
static void serial_putc(char c)
{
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
static void serial_putu(uint64_t v)
{
    char buf[21];
    int i = 0;
    if (v == 0) { serial_putc('0'); return; }
    while (v) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) serial_putc(buf[--i]);
}

static _Noreturn void halt_forever(void)
{
    for (;;)
        __asm__ volatile("cli; hlt");
}

static framebuffer g_fb;
static int g_fb_ok;

static _Noreturn void panic(const char *msg)
{
    serial_puts("[kernel] PANIC: ");
    serial_puts(msg);
    serial_puts("\nTUSHI-NEXT-PANIC\n");
    if (g_fb_ok) {
        fb_gradient(&g_fb, 0x3a0a12, 0x12040a);
        fb_draw_text(&g_fb, 40, 40, "TUSHI OS NEXT - KERNEL PANIC",
                     0xffffff, 3);
        fb_draw_text(&g_fb, 40, 90, msg, 0xffb3ba, 2);
    }
    halt_forever();
}

/* Append decimal v to buf at pos; returns new pos. buf must be big enough. */
static int buf_putu(char *buf, int pos, uint64_t v)
{
    char tmp[21];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) buf[pos++] = tmp[--i];
    buf[pos] = '\0';
    return pos;
}
static int buf_puts(char *buf, int pos, const char *s)
{
    while (*s) buf[pos++] = *s++;
    buf[pos] = '\0';
    return pos;
}

void kernel_main(const tushi_boot_info *info)
{
    serial_init();
    serial_puts("[kernel] Tushi Kernel starting\n");

    if (!info || info->magic != TUSHI_BOOT_MAGIC)
        panic("BAD BOOT INFO MAGIC");
    if (info->version != TUSHI_BOOT_VERSION)
        panic("UNSUPPORTED BOOT INFO VERSION");
    if (info->struct_size < sizeof(tushi_boot_info))
        panic("BOOT INFO TOO SMALL");
    serial_puts("[kernel] boot info v");
    serial_putu(info->version);
    serial_puts(" ok\n");

    memmap_stats st = memmap_analyze(
        (const void *)(uintptr_t)info->memmap_addr, info->memmap_size,
        info->memmap_desc_size);
    uint64_t ram_mib = st.conventional_bytes / (1024 * 1024);
    serial_puts("[kernel] memory regions=");
    serial_putu(st.regions);
    serial_puts(" conventional MiB=");
    serial_putu(ram_mib);
    serial_puts("\n");
    serial_puts("MEM_REGIONS=");
    serial_putu(st.regions);
    serial_puts("\nRAM_MIB=");
    serial_putu(ram_mib);
    serial_puts("\n");
    serial_puts(info->acpi_rsdp ? "RSDP=present\n" : "RSDP=absent\n");

    if (info->fb_base && info->fb_width >= 320 && info->fb_width <= 16384 &&
        info->fb_height >= 200 && info->fb_height <= 16384 &&
        info->fb_stride >= info->fb_width &&
        info->fb_size >= (uint64_t)info->fb_stride * info->fb_height * 4 &&
        info->fb_pixel_format <= TUSHI_PIXEL_BGRX) {
        g_fb.pixels = (volatile uint32_t *)(uintptr_t)info->fb_base;
        g_fb.width = info->fb_width;
        g_fb.height = info->fb_height;
        g_fb.stride = info->fb_stride ? info->fb_stride : info->fb_width;
        g_fb.format = info->fb_pixel_format;
        g_fb_ok = 1;
    }
    serial_puts("FB=");
    serial_putu(info->fb_width);
    serial_puts("x");
    serial_putu(info->fb_height);
    serial_puts(" STRIDE=");
    serial_putu(info->fb_stride);
    serial_puts("\n");

    if (g_fb_ok) {
        /* Identity screen: signature gradient, glass-ish panel, title. */
        fb_gradient(&g_fb, 0x0b1e4b, 0x0a7c86);
        int32_t w = (int32_t)g_fb.width, h = (int32_t)g_fb.height;
        int32_t pw = w * 3 / 4, ph = h / 2;
        int32_t px = (w - pw) / 2, py = (h - ph) / 2;
        fb_fill_rect(&g_fb, px, py, pw, ph, 0x10233f);
        fb_fill_rect(&g_fb, px, py, pw, 4, 0x37e0c8);
        fb_fill_rect(&g_fb, px, py + ph - 4, pw, 4, 0x37e0c8);

        const char *title = "TUSHI OS NEXT";
        int32_t scale = w >= 900 ? 8 : 5;
        int32_t tw = fb_text_width(title, scale);
        fb_draw_text(&g_fb, (w - tw) / 2, py + 40, title, 0xffffff, scale);

        const char *sub = "FIRST BOOT - MILESTONE 1";
        int32_t sw = fb_text_width(sub, 3);
        fb_draw_text(&g_fb, (w - sw) / 2, py + 40 + 7 * scale + 24, sub,
                     0x9fe8dc, 3);

        char line[96];
        int pos = 0;
        pos = buf_puts(line, pos, "FB ");
        pos = buf_putu(line, pos, info->fb_width);
        pos = buf_puts(line, pos, "X");
        pos = buf_putu(line, pos, info->fb_height);
        pos = buf_puts(line, pos, "  FREE RAM ");
        pos = buf_putu(line, pos, ram_mib);
        pos = buf_puts(line, pos, " MIB  RSDP ");
        pos = buf_puts(line, pos, info->acpi_rsdp ? "OK" : "ABSENT");
        int32_t lw = fb_text_width(line, 2);
        fb_draw_text(&g_fb, (w - lw) / 2, py + ph - 56, line, 0xd7e6f5, 2);
        serial_puts("[kernel] identity screen drawn\n");
    } else {
        serial_puts("[kernel] WARNING no usable framebuffer\n");
    }

    serial_puts("TUSHI-NEXT-BOOT-OK\n");
    halt_forever();
}
