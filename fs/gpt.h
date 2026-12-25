/* GPT partition table parsing (M10), pure logic over blockdev.
 * Only reading/validation: the installer writes GPTs from ring 3
 * (apps/installer.c) and scripts/make-gpt.py writes them host-side;
 * both must agree with this parser and the GUIDs below. */
#ifndef TUSHI_FS_GPT_H
#define TUSHI_FS_GPT_H

#include <stdint.h>
#include "block.h"

/* EFI System Partition type GUID C12A7328-F81F-11D2-BA4B-00A0C93EC93B
 * in GPT on-disk (mixed-endian) byte order. */
static const uint8_t GPT_TYPE_ESP[16] = {
    0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
    0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b
};
/* TushiFS root partition type GUID, ours:
 * 54555348-4946-4e58-5401-000000000001 ("TUSHIFNXT" + 1). */
static const uint8_t GPT_TYPE_TUSHIFS[16] = {
    0x48, 0x53, 0x55, 0x54, 0x46, 0x49, 0x58, 0x4e,
    0x54, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};

typedef struct {
    uint8_t type_guid[16];
    uint64_t first_lba;
    uint64_t last_lba; /* inclusive */
    uint64_t attrs;
} gpt_part_t;

/* Parse and validate the GPT on dev (protective MBR optional check,
 * header signature/CRC, entries CRC, bounds). Stores up to max
 * non-empty partitions. Returns count >= 0, or negative:
 * -1 not GPT, -2 corrupt (CRC/bounds), -3 I/O. */
int gpt_parse(blockdev_t *dev, gpt_part_t *out, int max);

/* Find first partition with the given type GUID. 0 ok, -1 absent. */
int gpt_find(const gpt_part_t *parts, int count, const uint8_t guid[16],
             gpt_part_t *out);

/* CRC32 (IEEE, as GPT uses). Pure, shared with writers/tests. */
uint32_t gpt_crc32(const uint8_t *data, uint64_t len);

#endif
