/* M9 self-tests: AHCI, USB HID (UHCI), AC97 audio, virtio-net +
 * IPv4 stack, ACPI parse. Each device is optional: absent devices
 * are skipped cleanly (normal boots attach none of them), present
 * devices must pass real I/O or the milestone marker is withheld.
 * TUSHI-NEXT-M9-OK is emitted only when AHCI + USB HID + audio +
 * networking all passed in this boot (the boot test attaches all
 * of them). Failures never panic the boot. */
#include <stddef.h>
#include "kernel.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "ahci.h"
#include "nvme.h"
#include "uhci.h"
#include "ac97.h"
#include "net.h"
#include "acpi.h"
#include "tushifs.h"
#include "ps2.h"
#include "vfs.h"

static void marker_u64(const char *name, uint64_t v)
{
    char buf[20];
    int i = 0;
    serial_puts(name);
    if (v == 0)
        serial_putc('0');
    while (v) {
        buf[i++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (i)
        serial_putc(buf[--i]);
    serial_putc('\n');
}

/* --- AHCI: raw pattern persistence + TushiFS on an offset window --- */
typedef struct {
    blockdev_t *inner;
    uint64_t off;
    uint64_t count;
} win_ctx_t;
static int win_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    win_ctx_t *w = ctx;
    if (lba > w->count || (uint64_t)count > w->count - lba)
        return BLOCK_ERR_RANGE;
    return w->inner->read(w->inner->ctx, w->off + lba, count, buf);
}
static int win_write(void *ctx, uint64_t lba, uint32_t count,
                     const void *buf)
{
    win_ctx_t *w = ctx;
    if (lba > w->count || (uint64_t)count > w->count - lba)
        return BLOCK_ERR_RANGE;
    return w->inner->write(w->inner->ctx, w->off + lba, count, buf);
}
static int win_flush(void *ctx)
{
    win_ctx_t *w = ctx;
    return w->inner->flush ? w->inner->flush(w->inner->ctx) : 0;
}

static uint8_t ahci_pattern(uint64_t i)
{
    return (uint8_t)((i * 37 + (i >> 8) * 11 + 0xA5) & 0xff);
}

static int test_ahci(void)
{
    /* Pick a SAFE scratch candidate: on q35 the boot ESP itself is
     * an AHCI disk (candidate 0) and must never be written by this
     * test. A disk is safe only if sector 0 is all-zero (blank, or
     * our previous test image whose pattern lives at LBA 2048);
     * MBR/GPT/FAT signatures mean somebody's filesystem: skip it. */
    static blockdev_t dev;
    static uint8_t sec0[512];
    int chosen = -1;
    for (int nth = 0; nth < 4; nth++) {
        if (ahci_init_candidate(nth, &dev) != 0)
            break;
        if (dev.read(dev.ctx, 0, 1, sec0) != 0)
            continue;
        int zero = 1;
        for (int i = 0; i < 512; i++)
            if (sec0[i] != 0)
                zero = 0;
        klog(LOG_INFO, "ahci", "candidate %u model=%s sectors=%u safe=%u",
             (uint64_t)nth, ahci_model_nth(nth),
             ahci_sectors_nth(nth), (uint64_t)zero);
        if (zero) {
            chosen = nth;
            break;
        }
    }
    if (chosen < 0) {
        serial_puts("M9-SKIP-AHCI\n");
        return 0; /* absent or only boot disks: not a failure */
    }
    marker_u64("AHCI_SECTORS=", ahci_sectors_nth(chosen));
    if (dev.sector_count < 16384) {
        serial_puts("M9-FAIL-AHCI-SMALL\n");
        return -1;
    }
    static uint8_t buf[4096];
    /* Raw pattern at LBA 2048: write+verify first boot, verify-only
     * (persistence) on later boots of the same image. */
    if (dev.read(dev.ctx, 2048, 8, buf) != 0)
        goto fail;
    int existed = 1;
    for (uint64_t i = 0; i < sizeof(buf); i++)
        if (buf[i] != ahci_pattern(i))
            existed = 0;
    if (!existed) {
        for (uint64_t i = 0; i < sizeof(buf); i++)
            buf[i] = ahci_pattern(i);
        if (dev.write(dev.ctx, 2048, 8, buf) != 0)
            goto fail;
        if (dev.flush && dev.flush(dev.ctx) != 0)
            goto fail;
        memset(buf, 0, sizeof(buf));
        if (dev.read(dev.ctx, 2048, 8, buf) != 0)
            goto fail;
        for (uint64_t i = 0; i < sizeof(buf); i++)
            if (buf[i] != ahci_pattern(i))
                goto fail;
    } else {
        serial_puts("AHCI-PERSIST-OK\n");
    }
    /* TushiFS in a window starting at LBA 4096 (raw pattern area and
     * partition-table area stay untouched). */
    static win_ctx_t win;
    static blockdev_t wdev;
    win.inner = &dev;
    win.off = 4096;
    win.count = dev.sector_count - 4096;
    if (win.count > 65536)
        win.count = 65536; /* 32 MiB window, TushiFS v1 limit */
    wdev.ctx = &win;
    wdev.sector_count = win.count;
    wdev.read = win_read;
    wdev.write = win_write;
    wdev.flush = win_flush;
    static tushifs_t fs;
    int rc = tushifs_mount(&fs, &wdev);
    if (rc == TUSHIFS_ERR_BLANK) {
        if (tushifs_format(&wdev) != 0)
            goto fail;
        rc = tushifs_mount(&fs, &wdev);
    }
    if (rc != 0)
        goto fail;
    tushifs_stat_t st;
    if (tushifs_stat(&fs, "/ahci-hello.txt", &st) != 0) {
        if (tushifs_create(&fs, "/ahci-hello.txt", 0) != 0)
            goto fail;
        const char *msg = "tushi-ahci-tushifs-ok\n";
        uint64_t wrote = 0;
        if (tushifs_write(&fs, "/ahci-hello.txt", 0, msg, 22,
                          &wrote) != 0 ||
            wrote != 22)
            goto fail;
    }
    char rbuf[32];
    uint64_t got = 0;
    if (tushifs_read(&fs, "/ahci-hello.txt", 0, rbuf, 22, &got) != 0 ||
        got != 22)
        goto fail;
    const char *want = "tushi-ahci-tushifs-ok\n";
    for (int i = 0; i < 22; i++)
        if (rbuf[i] != want[i])
            goto fail;
    serial_puts("AHCI-TUSHIFS-OK\n");
    serial_puts("AHCI-OK\n");
    return 1;
fail:
    serial_puts("M9-FAIL-AHCI\n");
    return -1;
}

/* --- NVMe: same safe-scratch discipline as AHCI --- */
static int test_nvme(void)
{
    static blockdev_t dev;
    if (nvme_init(&dev) != 0) {
        serial_puts("M9-SKIP-NVME\n");
        return 0;
    }
    static uint8_t sec0[512];
    if (dev.read(dev.ctx, 0, 1, sec0) != 0)
        goto fail;
    int zero = 1;
    for (int i = 0; i < 512; i++)
        if (sec0[i] != 0)
            zero = 0;
    if (!zero) {
        /* Somebody's filesystem: never write. Presence + identify
         * + sector-0 read still prove the driver path. */
        serial_puts("NVME-PRESENT-UNSAFE-SKIP-WRITE\n");
        return 0;
    }
    marker_u64("NVME_SECTORS=", nvme_sectors());
    if (dev.sector_count < 16384)
        goto fail;
    static uint8_t buf[4096];
    if (dev.read(dev.ctx, 2048, 8, buf) != 0)
        goto fail;
    int existed = 1;
    for (uint64_t i = 0; i < sizeof(buf); i++)
        if (buf[i] != ahci_pattern(i))
            existed = 0;
    if (!existed) {
        for (uint64_t i = 0; i < sizeof(buf); i++)
            buf[i] = ahci_pattern(i);
        if (dev.write(dev.ctx, 2048, 8, buf) != 0)
            goto fail;
        if (dev.flush && dev.flush(dev.ctx) != 0)
            goto fail;
        memset(buf, 0, sizeof(buf));
        if (dev.read(dev.ctx, 2048, 8, buf) != 0)
            goto fail;
        for (uint64_t i = 0; i < sizeof(buf); i++)
            if (buf[i] != ahci_pattern(i))
                goto fail;
    } else {
        serial_puts("NVME-PERSIST-OK\n");
    }
    static win_ctx_t win;
    static blockdev_t wdev;
    win.inner = &dev;
    win.off = 4096;
    win.count = dev.sector_count - 4096;
    if (win.count > 65536)
        win.count = 65536;
    wdev.ctx = &win;
    wdev.sector_count = win.count;
    wdev.read = win_read;
    wdev.write = win_write;
    wdev.flush = win_flush;
    static tushifs_t fs;
    int rc = tushifs_mount(&fs, &wdev);
    if (rc == TUSHIFS_ERR_BLANK) {
        if (tushifs_format(&wdev) != 0)
            goto fail;
        rc = tushifs_mount(&fs, &wdev);
    }
    if (rc != 0)
        goto fail;
    tushifs_stat_t st;
    if (tushifs_stat(&fs, "/nvme-hello.txt", &st) != 0) {
        if (tushifs_create(&fs, "/nvme-hello.txt", 0) != 0)
            goto fail;
        const char *msg = "tushi-nvme-tushifs-ok\n";
        uint64_t wrote = 0;
        if (tushifs_write(&fs, "/nvme-hello.txt", 0, msg, 22,
                          &wrote) != 0 || wrote != 22)
            goto fail;
    }
    char rbuf[32];
    uint64_t got = 0;
    if (tushifs_read(&fs, "/nvme-hello.txt", 0, rbuf, 22, &got) != 0 ||
        got != 22)
        goto fail;
    const char *want = "tushi-nvme-tushifs-ok\n";
    for (int i = 0; i < 22; i++)
        if (rbuf[i] != want[i])
            goto fail;
    serial_puts("NVME-TUSHIFS-OK\n");
    serial_puts("NVME-OK\n");
    return 1;
fail:
    serial_puts("M9-FAIL-NVME\n");
    return -1;
}

/* --- USB HID: enumerate, then wait briefly for injected input --- */
static int test_usb(void)
{
    if (uhci_init() != 0) {
        serial_puts("M9-SKIP-USB\n");
        return 0;
    }
    if (!uhci_keyboard_present() && !uhci_mouse_present()) {
        serial_puts("M9-FAIL-USB-NOHID\n");
        return -1;
    }
    marker_u64("USB_KBD=", (uint64_t)uhci_keyboard_present());
    marker_u64("USB_MOUSE=", (uint64_t)uhci_mouse_present());
    serial_puts("USB-READY\n");
    /* The boot test injects sendkey/mouse_move after USB-READY.
     * Wait up to 5 s for a real HID report; on a human's machine
     * this is just a short input window at boot. */
    uint64_t before = uhci_reports();
    uint64_t deadline = pit_ticks() + 500;
    while (pit_ticks() < deadline) {
        uhci_poll();
        if (uhci_reports() > before)
            break;
        /* Drain the shared ring so desktop does not get stale
         * test keys; count what arrived. */
        tushi_input_event_t ev;
        while (ps2_poll_event(&ev)) {
        }
        __asm__ volatile("hlt");
    }
    if (uhci_reports() == before) {
        serial_puts("M9-FAIL-USB-NOINPUT\n");
        return -1;
    }
    marker_u64("USB_REPORTS=", uhci_reports() - before);
    serial_puts("USB-HID-OK\n");
    return 1;
}

/* --- AC97 tone (boot test analyses the captured WAV) --- */
static int test_audio(void)
{
    if (ac97_init() != 0) {
        serial_puts("M9-SKIP-AUDIO\n");
        return 0;
    }
    if (ac97_play_tone(440, 600) != 0) {
        serial_puts("M9-FAIL-AUDIO\n");
        return -1;
    }
    serial_puts("AUDIO-OK\n");
    return 1;
}

/* --- Networking: DHCP/ARP/ICMP/DNS/TCP vs harness peer --- */
static int test_net(void)
{
    if (net_init() != 0) {
        serial_puts("M9-SKIP-NET\n");
        return 0;
    }
    if (net_dhcp() != 0) {
        serial_puts("M9-FAIL-DHCP\n");
        return -1;
    }
    const net_info_t *ni = net_info();
    klog(LOG_INFO, "net", "ip=%x gw=%x dns=%x", (uint64_t)ni->ip,
         (uint64_t)ni->gateway, (uint64_t)ni->dns);
    marker_u64("NET_IP=", ni->ip);
    serial_puts("DHCP-OK\n");
    if (net_ping(ni->gateway, 300) != 0) {
        serial_puts("M9-FAIL-PING\n");
        return -1;
    }
    serial_puts("PING-OK\n");
    uint32_t dns_ip = 0;
    /* First the DHCP-configured DNS server (10.0.2.3; in the boot
     * harness that is the Python network peer, because this host
     * sandbox blocks UDP egress so slirp's DNS proxy is
     * unreachable - pcap-verified). Fall back to a local test
     * server at gateway:15353, and say which path answered. */
    if (net_dns("example.com", &dns_ip) == 0 && dns_ip != 0) {
        serial_puts("DNS-VIA-DHCP-DNS-SERVER\n");
    } else if (net_dns_at("example.com", ni->gateway, 15353,
                          &dns_ip) == 0 && dns_ip != 0) {
        serial_puts("DNS-VIA-LOCAL-TEST-SERVER\n");
    } else {
        serial_puts("M9-FAIL-DNS\n");
        return -1;
    }
    marker_u64("DNS_IP=", dns_ip);
    serial_puts("DNS-OK\n");
    /* Host test server (boot_test.py) listens on the host; slirp
     * maps it at the gateway address. Port fixed by the test. */
    static const uint8_t ping_msg[] = "TUSHI-TCP-PING";
    static uint8_t recv_buf[256];
    uint32_t recv_len = 0;
    if (net_tcp_exchange(ni->gateway, 18080, ping_msg,
                         sizeof(ping_msg) - 1, recv_buf,
                         sizeof(recv_buf), &recv_len) != 0) {
        serial_puts("M9-FAIL-TCP\n");
        return -1;
    }
    const char *want = "TUSHI-TCP-PONG";
    if (recv_len < 14) {
        serial_puts("M9-FAIL-TCP-SHORT\n");
        return -1;
    }
    for (int i = 0; i < 14; i++)
        if (recv_buf[i] != (uint8_t)want[i]) {
            serial_puts("M9-FAIL-TCP-PAYLOAD\n");
            return -1;
        }
    serial_puts("TCP-OK\n");
    serial_puts("NET-OK\n");
    return 1;
}

/* Production device init (no self-test): USB HID + network come up
 * for the desktop; init loop polls them. No disk writes, no tone,
 * no test traffic. */
static void production_init(void)
{
    if (uhci_init() == 0)
        serial_puts("USB-HID-READY\n");
    if (net_init() == 0 && net_dhcp() == 0)
        serial_puts("NET-READY\n");
    (void)ac97_init();
}

int m9_selftest(int level, int gate)
{
    /* ACPI parse + APIC switch happen in main.c phase 2 (M11
     * fase 4), before the scheduler; markers ACPI-OK/APIC-OK or
     * APIC-FALLBACK are already emitted by the time we run. */

    /* Destructive/network self-test ONLY behind the live/test
     * gate (M11 F4: \\SELFTEST on ESP or /etc/selftest on root;
     * installed systems carry neither). A normal boot must not
     * write disks, play tones or emit test traffic. */
    if (!gate) {
        serial_puts("M9-SKIP-SELFTEST\n");
        production_init();
        return level;
    }
    int ahci = test_ahci();
    int nvme = test_nvme();
    int usb = test_usb();
    int audio = test_audio();
    int net = test_net();
    if (ahci == 1 && nvme == 1 && usb == 1 && audio == 1 &&
        net == 1) {
        serial_puts("TUSHI-NEXT-M9-OK\n");
        return 9;
    }
    if (ahci < 0 || nvme < 0 || usb < 0 || audio < 0 || net < 0)
        serial_puts("M9-SELFTEST-FAIL\n");
    return level;
}
