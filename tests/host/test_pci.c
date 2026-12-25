/* Host unit tests for the pure parts of drivers/pci.c and
 * drivers/virtio_blk.c: BAR decoding, virtqueue layout arithmetic,
 * device-visible struct layouts, and virtio_blk_init argument/device
 * rejection (paths that must not touch hardware). Port I/O functions
 * are linked but never executed here; the real device path is only
 * exercised by booting QEMU with a virtio-blk device.
 *
 * Standalone main: gcc -std=c11 -Wall -Wextra -Werror
 *   -fsanitize=address,undefined -Iarch/x86_64 -Idrivers
 *   tests/host/test_pci.c drivers/pci.c drivers/virtio_blk.c
 *   -o /tmp/test_pci && /tmp/test_pci */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "pci.h"
#include "virtio_blk.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

static void test_bar_decode(void)
{
    pci_bar_t b;

    CHECK("bar io decode",
          pci_bar_decode(0x0000C001u, 0xDEADBEEFu, &b) == 0
          && b.is_io == 1 && b.is_64 == 0 && b.prefetchable == 0
          && b.addr == 0xC000u);
    CHECK("bar io addr zero implemented",
          pci_bar_decode(0x00000001u, 0, &b) == 0
          && b.is_io == 1 && b.addr == 0);
    CHECK("bar mem32 decode",
          pci_bar_decode(0xFEBF0000u, 0xDEADBEEFu, &b) == 0
          && b.is_io == 0 && b.is_64 == 0 && b.prefetchable == 0
          && b.addr == 0xFEBF0000u);
    CHECK("bar mem32 prefetchable",
          pci_bar_decode(0xFEBF0008u, 0, &b) == 0
          && b.is_io == 0 && b.prefetchable == 1
          && b.addr == 0xFEBF0000u);
    CHECK("bar mem64 decode",
          pci_bar_decode(0x80000004u, 0x00000002u, &b) == 0
          && b.is_io == 0 && b.is_64 == 1 && b.prefetchable == 0
          && b.addr == 0x280000000ull);
    CHECK("bar mem64 prefetchable",
          pci_bar_decode(0x8000000Cu, 0x00000002u, &b) == 0
          && b.is_64 == 1 && b.prefetchable == 1
          && b.addr == 0x280000000ull);
    CHECK("bar mem64 high addr",
          pci_bar_decode(0x00000004u, 0xFFFFFFFFu, &b) == 0
          && b.addr == 0xFFFFFFFF00000000ull);
    CHECK("bar unimplemented rejected",
          pci_bar_decode(0, 0, &b) == -1);
    CHECK("bar type 1 below-1MiB accepted",
          pci_bar_decode(0x000A0002u, 0, &b) == 0 && !b.is_io
          && !b.is_64 && b.addr == 0xA0000u);
    CHECK("bar reserved type 3 rejected",
          pci_bar_decode(0xFEBF0006u, 0, &b) == -1);
    CHECK("bar null out rejected",
          pci_bar_decode(0xFEBF0000u, 0, NULL) == -1);
}

static void test_queue_pages(void)
{
    /* Legacy layout: desc 16q + avail 4+2q, used ring page-aligned,
     * used 4+8q. */
    CHECK("queue pages q0", virtio_queue_pages(0) == 0);
    CHECK("queue pages q1", virtio_queue_pages(1) == 2);
    CHECK("queue pages q3", virtio_queue_pages(3) == 2);
    CHECK("queue pages q32", virtio_queue_pages(32) == 2);
    CHECK("queue pages q64", virtio_queue_pages(64) == 2);
    CHECK("queue pages q128", virtio_queue_pages(128) == 2);
    CHECK("queue pages q256", virtio_queue_pages(256) == 3);
    CHECK("queue pages q1024", virtio_queue_pages(1024) == 8);
}

static void test_layouts(void)
{
    CHECK("req hdr size 16", sizeof(virtio_blk_req_hdr_t) == 16);
    CHECK("req hdr offsets",
          offsetof(virtio_blk_req_hdr_t, type) == 0
          && offsetof(virtio_blk_req_hdr_t, reserved) == 4
          && offsetof(virtio_blk_req_hdr_t, sector) == 8);
    CHECK("desc size 16", sizeof(virtio_desc_t) == 16);
    CHECK("desc offsets",
          offsetof(virtio_desc_t, addr) == 0
          && offsetof(virtio_desc_t, len) == 8
          && offsetof(virtio_desc_t, flags) == 12
          && offsetof(virtio_desc_t, next) == 14);
    CHECK("used elem size 8", sizeof(virtio_used_elem_t) == 8);
    CHECK("chunk is bounce capacity",
          VIRTIO_BLK_CHUNK_SECTORS * BLOCK_SECTOR_SIZE == 4096u);
}

static int alloc_calls;
static uint64_t fake_alloc(uint32_t n, void *ctx)
{
    (void)n; (void)ctx;
    alloc_calls++;
    return 0;
}

static void *fake_phys_to_virt(uint64_t pa, void *ctx)
{
    (void)pa; (void)ctx;
    return NULL;
}

static void test_init_rejection(void)
{
    virtio_blk_t vb;
    pci_device_t pci;
    memset(&vb, 0, sizeof(vb));
    memset(&pci, 0, sizeof(pci));
    alloc_calls = 0;

    CHECK("init null vb", virtio_blk_init(NULL, &pci, fake_alloc,
                                          fake_phys_to_virt, NULL)
                              == BLOCK_ERR_INVAL);
    CHECK("init null pci", virtio_blk_init(&vb, NULL, fake_alloc,
                                           fake_phys_to_virt, NULL)
                               == BLOCK_ERR_INVAL);
    CHECK("init null alloc", virtio_blk_init(&vb, &pci, NULL,
                                             fake_phys_to_virt, NULL)
                                 == BLOCK_ERR_INVAL);
    CHECK("init null phys_to_virt",
          virtio_blk_init(&vb, &pci, fake_alloc, NULL, NULL)
              == BLOCK_ERR_INVAL);

    pci.vendor = 0x8086;
    pci.device = VIRTIO_BLK_DEVICE_ID;
    pci.bar[0] = 0xC001;
    CHECK("init wrong vendor nodev",
          virtio_blk_init(&vb, &pci, fake_alloc, fake_phys_to_virt, NULL)
              == BLOCK_ERR_NODEV);

    pci.vendor = VIRTIO_PCI_VENDOR_ID;
    pci.device = VIRTIO_BLK_DEVICE_ID_MODERN;
    CHECK("init modern device unsupp",
          virtio_blk_init(&vb, &pci, fake_alloc, fake_phys_to_virt, NULL)
              == BLOCK_ERR_UNSUPP);

    pci.device = 0x1000; /* virtio-net transitional, not block */
    CHECK("init non-block virtio nodev",
          virtio_blk_init(&vb, &pci, fake_alloc, fake_phys_to_virt, NULL)
              == BLOCK_ERR_NODEV);

    pci.device = VIRTIO_BLK_DEVICE_ID;
    pci.bar[0] = 0xFEBF0000u; /* memory BAR: no legacy I/O region */
    CHECK("init mem bar0 unsupp",
          virtio_blk_init(&vb, &pci, fake_alloc, fake_phys_to_virt, NULL)
              == BLOCK_ERR_UNSUPP);

    pci.bar[0] = 0; /* unimplemented BAR0 */
    CHECK("init zero bar0 unsupp",
          virtio_blk_init(&vb, &pci, fake_alloc, fake_phys_to_virt, NULL)
              == BLOCK_ERR_UNSUPP);

    CHECK("init rejection never allocated", alloc_calls == 0);
}

int main(void)
{
    test_bar_decode();
    test_queue_pages();
    test_layouts();
    test_init_rejection();
    printf("%d PASS / %d FAIL / 0 SKIP\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
