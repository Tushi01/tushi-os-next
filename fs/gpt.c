/* GPT parser: see gpt.h. Bounded reads only; every length from the
 * disk is validated before use (hostile image safe). */
#include "gpt.h"
#include <stddef.h>

uint32_t gpt_crc32(const uint8_t *data, uint64_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint64_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1));
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

int gpt_parse(blockdev_t *dev, gpt_part_t *out, int max)
{
    if (!dev || !dev->read || !out || max <= 0 || dev->sector_count < 34)
        return -1;
    static uint8_t hdr[512];
    if (dev->read(dev->ctx, 1, 1, hdr) != 0)
        return -3;
    static const char sig[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    for (int i = 0; i < 8; i++)
        if (hdr[i] != (uint8_t)sig[i])
            return -1;
    uint32_t hdr_size = rd32(hdr + 12);
    if (hdr_size < 92 || hdr_size > 512)
        return -2;
    uint32_t stored_crc = rd32(hdr + 16);
    uint8_t tmp[512];
    for (int i = 0; i < 512; i++)
        tmp[i] = hdr[i];
    tmp[16] = tmp[17] = tmp[18] = tmp[19] = 0;
    if (gpt_crc32(tmp, hdr_size) != stored_crc)
        return -2;
    uint64_t entries_lba = rd64(hdr + 72);
    uint32_t num_entries = rd32(hdr + 80);
    uint32_t entry_size = rd32(hdr + 84);
    uint32_t entries_crc = rd32(hdr + 88);
    if (entry_size < 128 || entry_size > 512 || (entry_size & 7) != 0)
        return -2;
    if (num_entries == 0 || num_entries > 256)
        return -2;
    uint64_t entries_bytes = (uint64_t)num_entries * entry_size;
    if (entries_bytes > 256u * 512u)
        return -2;
    uint64_t entries_sectors = (entries_bytes + 511) / 512;
    if (entries_lba < 2 || entries_sectors > dev->sector_count ||
        entries_lba > dev->sector_count - entries_sectors)
        return -2;
    static uint8_t entries[256 * 512];
    /* Read sector by sector into the static buffer (bounded above). */
    for (uint64_t s = 0; s < entries_sectors; s++)
        if (dev->read(dev->ctx, entries_lba + s, 1,
                      entries + s * 512) != 0)
            return -3;
    if (gpt_crc32(entries, entries_bytes) != entries_crc)
        return -2;
    int count = 0;
    for (uint32_t i = 0; i < num_entries && count < max; i++) {
        const uint8_t *e = entries + (uint64_t)i * entry_size;
        int empty = 1;
        for (int j = 0; j < 16; j++)
            if (e[j] != 0)
                empty = 0;
        if (empty)
            continue;
        uint64_t first = rd64(e + 32);
        uint64_t last = rd64(e + 40);
        if (first < entries_lba + entries_sectors || last < first ||
            last >= dev->sector_count)
            return -2;
        /* Overlapping partitions are corrupt (review M9/M10: an
         * ESP overlapping root would let the updater corrupt it). */
        for (int k = 0; k < count; k++)
            if (first <= out[k].last_lba && out[k].first_lba <= last)
                return -2;
        gpt_part_t *p = &out[count++];
        for (int j = 0; j < 16; j++)
            p->type_guid[j] = e[j];
        p->first_lba = first;
        p->last_lba = last;
        p->attrs = rd64(e + 48);
    }
    return count;
}

int gpt_find(const gpt_part_t *parts, int count, const uint8_t guid[16],
             gpt_part_t *out)
{
    if (!parts || !guid || !out)
        return -1;
    for (int i = 0; i < count; i++) {
        int same = 1;
        for (int j = 0; j < 16; j++)
            if (parts[i].type_guid[j] != guid[j])
                same = 0;
        if (same) {
            *out = parts[i];
            return 0;
        }
    }
    return -1;
}
