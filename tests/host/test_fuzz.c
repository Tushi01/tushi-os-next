/* Deterministic host fuzzing of the untrusted-input parsers
 * (swarm track G, hardening): ELF64, PE32+, TushiFS metadata,
 * lexical path resolution, sockaddr, /proc+/dev syntax and the
 * Wayland wire protocol (audit swarm2 G).  Fixed PRNG seed, fixed iteration
 * counts, structured mutations of valid seed images (byte flips,
 * interesting-value field writes, truncations) -- the same run
 * produces the same inputs on every host and in CI, so a crash
 * reproduces from the printed target + iteration alone.
 *
 * Run under ASan/UBSan (make test-host).  Accepted parses are
 * checked against the invariants the kernel loader relies on
 * (no W+X, entry in file-backed exec bytes, ranges inside the
 * buffer, ...): a parser that accepts a hostile image violating
 * them fails here even without a sanitizer hit.
 *
 * Optional argv[1] scales every iteration count (tools/fuzz.sh
 * uses it for longer local runs); the PASS count is unchanged.
 * Prints FUZZ-HOST PASS=<n> FAIL=<n> plus per-target mutation
 * and accepted counts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "elf64.h"
#include "pe32.h"
#include "tushifs.h"
#include "path_resolve.h"
#include "ipc_addr.h"
#include "procfs_parse.h"
#include "devfs.h"
#include "wayland.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* ---- deterministic PRNG (xorshift64*) ---- */
static uint64_t rng_state = 0x545553484946555aULL; /* "TUSHIFUZ" */
static uint64_t rnd(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 0x2545f4914f6cdd1dULL;
}
static uint64_t rnd_below(uint64_t n) { return n ? rnd() % n : 0; }

static const uint64_t interesting[] = {
    0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 48, 56, 63, 64, 65, 127, 128,
    255, 256, 511, 512, 1024, 0xfff, 0x1000, 0x1001, 0x2000, 0x4000,
    0xffff, 0x10000, 0x7fffffffULL, 0x80000000ULL, 0xffffffffULL,
    0x100000000ULL, 0x7fffffffffffULL, 0x800000000000ULL,
    0xffffffffffffffffULL, 0x400000, 0x140000000ULL, 62, 0x8664,
};
#define N_INTERESTING (sizeof(interesting) / sizeof(interesting[0]))

/* 1..8 structured mutations in buf[0..size).  Bias: half the
 * writes land in the first `hot` bytes (headers/tables), where
 * parser decisions live. */
/* base > 0 skips a prefix (magic/ehdr) so more inputs survive
 * the first checks and reach segment/table validation. */
static void mutate_from(uint8_t *buf, uint64_t size, uint64_t hot,
                        uint64_t base)
{
    if (base >= size)
        base = 0;
    int n = 1 + (int)rnd_below(8);
    for (int i = 0; i < n; i++) {
        uint64_t span = (hot && (rnd() & 1)) ? hot : size;
        if (span <= base)
            span = size;
        uint64_t off = base + rnd_below(span - base);
        switch (rnd_below(5)) {
        case 0: /* byte flip */
            buf[off] ^= (uint8_t)(1u << rnd_below(8));
            break;
        case 1: /* byte set */
            buf[off] = (uint8_t)rnd();
            break;
        case 2: { /* u16 interesting */
            if (off + 2 > size) break;
            uint16_t v = (uint16_t)interesting[rnd_below(N_INTERESTING)];
            memcpy(buf + off, &v, 2);
            break;
        }
        case 3: { /* u32 interesting */
            if (off + 4 > size) break;
            uint32_t v = (uint32_t)interesting[rnd_below(N_INTERESTING)];
            memcpy(buf + off, &v, 4);
            break;
        }
        default: { /* u64 interesting */
            if (off + 8 > size) break;
            uint64_t v = interesting[rnd_below(N_INTERESTING)];
            memcpy(buf + off, &v, 8);
            break;
        }
        }
    }
}

static long g_scale = 1;

/* ================= ELF64 ================= */
#define ELF_BUFSZ 0x4000
static void elf_wr16(uint8_t *b, uint64_t o, uint16_t v) { memcpy(b + o, &v, 2); }
static void elf_wr32(uint8_t *b, uint64_t o, uint32_t v) { memcpy(b + o, &v, 4); }
static void elf_wr64(uint8_t *b, uint64_t o, uint64_t v) { memcpy(b + o, &v, 8); }

static void elf_phdr(uint8_t *b, int i, uint32_t type, uint32_t flags,
                     uint64_t off, uint64_t va, uint64_t fsz, uint64_t msz)
{
    uint64_t ph = 64 + (uint64_t)i * 56;
    elf_wr32(b, ph + 0, type);
    elf_wr32(b, ph + 4, flags);
    elf_wr64(b, ph + 8, off);
    elf_wr64(b, ph + 16, va);
    elf_wr64(b, ph + 24, va);
    elf_wr64(b, ph + 32, fsz);
    elf_wr64(b, ph + 40, msz);
    elf_wr64(b, ph + 48, 0x1000);
}

/* Seed corpus (2 images): ET_EXEC native-note and ET_DYN dynamic
 * with PT_INTERP + PT_DYNAMIC, 6 phdrs each. */
static void elf_seed(uint8_t *b, int dyn)
{
    uint64_t base = dyn ? 0 : 0x400000;
    memset(b, 0, ELF_BUFSZ);
    b[0] = 0x7f; b[1] = 'E'; b[2] = 'L'; b[3] = 'F';
    b[4] = 2; b[5] = 1; b[6] = 1;
    elf_wr16(b, 16, dyn ? 3 : 2);
    elf_wr16(b, 18, 62);
    elf_wr32(b, 20, 1);
    elf_wr64(b, 24, base + 0x1000);
    elf_wr64(b, 32, 64);
    elf_wr16(b, 52, 64);
    elf_wr16(b, 54, 56);
    elf_wr16(b, 56, 6);
    elf_phdr(b, 0, 1, 4, 0x0000, base + 0x0000, 0x400, 0x400);
    elf_phdr(b, 1, 1, 5, 0x1000, base + 0x1000, 0x100, 0x100);
    elf_phdr(b, 2, 1, 6, 0x2000, base + 0x2000, 0x80, 0x100);
    elf_phdr(b, 3, 3, 4, 0x3000, base + 0x3000, 19, 19);   /* INTERP */
    memcpy(b + 0x3000, "/lib/ld-tushi.so.1", 19);
    elf_phdr(b, 4, 2, 6, 0x3080, base + 0x3080, 0x40, 0x40); /* DYNAMIC */
    elf_phdr(b, 5, 4, 4, 0x3100, base + 0x3100, 16, 16);     /* NOTE */
    elf_wr32(b, 0x3100, 6); elf_wr32(b, 0x3104, 0); elf_wr32(b, 0x3108, 1);
    memcpy(b + 0x310c, "Tushi", 6);
}

static int elf_invariants(const elf64_info_t *info,
                          const elf64_segment_t *segs, int nseg,
                          uint64_t size)
{
    if (nseg < 1 || nseg > ELF64_MAX_SEGMENTS)
        return 0;
    uint64_t total = 0;
    int entry_ok = 0;
    for (int i = 0; i < nseg; i++) {
        const elf64_segment_t *s = &segs[i];
        if (s->filesz > s->memsz || s->memsz == 0)
            return 0;
        if ((s->flags & 2) && (s->flags & 1))
            return 0; /* W+X */
        if (s->offset > size || s->filesz > size - s->offset)
            return 0;
        if (s->vaddr < info->load_min ||
            s->vaddr + s->memsz > info->load_max ||
            s->vaddr + s->memsz < s->vaddr)
            return 0;
        total += s->memsz;
        if ((s->flags & 1) && info->entry >= s->vaddr &&
            info->entry - s->vaddr < s->filesz)
            entry_ok = 1;
        for (int j = i + 1; j < nseg; j++) {
            uint64_t a0 = s->vaddr, a1 = a0 + s->memsz;
            uint64_t b0 = segs[j].vaddr, b1 = b0 + segs[j].memsz;
            if (b0 < a1 && a0 < b1)
                return 0; /* overlap */
        }
    }
    if (!entry_ok || total > (32ULL << 20))
        return 0;
    if (info->has_interp &&
        !memchr(info->interp, '\0', sizeof(info->interp)))
        return 0;
    return 1;
}

static void fuzz_elf(long iters)
{
    static uint8_t seed[ELF_BUFSZ];
    long accepted = 0;
    int bad = 0;
    for (long it = 0; it < iters && !bad; it++) {
        elf_seed(seed, (int)(it & 1));
        uint64_t size = ELF_BUFSZ;
        if (rnd_below(8) == 0)
            size = rnd_below(ELF_BUFSZ); /* truncation */
        uint8_t *buf = malloc(size ? size : 1);
        if (!buf) { bad = 1; break; }
        memcpy(buf, seed, size);
        if (size)
            mutate_from(buf, size, size < 0x400 ? size : 0x400,
                        it % 3 == 0 ? 64 : 0);
        elf64_info_t info;
        elf64_segment_t segs[ELF64_MAX_SEGMENTS];
        int nseg = -1;
        int rc = elf64_parse(buf, size, &info, segs, &nseg);
        if (rc == 0) {
            accepted++;
            if (!elf_invariants(&info, segs, nseg, size)) {
                printf("FAIL elf-invariant iter=%ld size=%llu\n",
                       it, (unsigned long long)size);
                bad = 1;
            }
            /* interp policy helper on whatever was accepted */
            if (info.has_interp)
                (void)elf64_interp_path_ok(info.interp);
        } else if (rc > -1 || rc < -19) {
            printf("FAIL elf-errcode iter=%ld rc=%d\n", it, rc);
            bad = 1;
        }
        free(buf);
    }
    printf("FUZZ elf64 mutations=%ld accepted=%ld\n", iters, accepted);
    CHECK("fuzz-elf64-no-crash-invariants", !bad);
    CHECK("fuzz-elf64-seeds-reach-accept", accepted > 0);
}

/* ================= PE32+ ================= */
#define PE_BUFSZ 0xc00
#define PE_OPT 0x98
#define PE_SEC(i) (0x188 + (i) * 40)
#define PE_RDATA(rva) (0x600 + ((rva) - 0x2000))
static void pe_put16(uint8_t *b, size_t o, uint16_t v) { memcpy(b + o, &v, 2); }
static void pe_put32(uint8_t *b, size_t o, uint32_t v) { memcpy(b + o, &v, 4); }
static void pe_put64(uint8_t *b, size_t o, uint64_t v) { memcpy(b + o, &v, 8); }
static void pe_section(uint8_t *b, int i, const char *name, uint32_t vsize,
                       uint32_t va, uint32_t raw_size, uint32_t raw_ptr,
                       uint32_t chars)
{
    size_t off = PE_SEC(i);
    memset(b + off, 0, 40);
    memcpy(b + off, name, strlen(name));
    pe_put32(b, off + 8, vsize);
    pe_put32(b, off + 12, va);
    pe_put32(b, off + 16, raw_size);
    pe_put32(b, off + 20, raw_ptr);
    pe_put32(b, off + 36, chars);
}
static void pe_seed(uint8_t *b)
{
    memset(b, 0, PE_BUFSZ);
    b[0] = 'M'; b[1] = 'Z';
    pe_put32(b, 0x3c, 0x80);
    memcpy(b + 0x80, "PE\0\0", 4);
    pe_put16(b, 0x84, 0x8664);
    pe_put16(b, 0x86, 3);
    pe_put16(b, 0x94, 240);
    pe_put16(b, 0x96, 0x0022);
    pe_put16(b, PE_OPT + 0, 0x20b);
    pe_put32(b, PE_OPT + 16, 0x1000);
    pe_put64(b, PE_OPT + 24, 0x140000000ULL);
    pe_put32(b, PE_OPT + 32, 0x1000);
    pe_put32(b, PE_OPT + 36, 0x200);
    pe_put32(b, PE_OPT + 56, 0x5000);
    pe_put32(b, PE_OPT + 60, 0x400);
    pe_put16(b, PE_OPT + 68, 3);
    pe_put16(b, PE_OPT + 70, 0x0160);
    pe_put32(b, PE_OPT + 108, 16);
    pe_put32(b, PE_OPT + 112 + 0 * 8, 0x2100); /* export */
    pe_put32(b, PE_OPT + 112 + 0 * 8 + 4, 0x80);
    pe_put32(b, PE_OPT + 112 + 1 * 8, 0x2000); /* import */
    pe_put32(b, PE_OPT + 112 + 1 * 8 + 4, 0xc0);
    pe_put32(b, PE_OPT + 112 + 5 * 8, 0x2200); /* reloc */
    pe_put32(b, PE_OPT + 112 + 5 * 8 + 4, 12);
    pe_put32(b, PE_OPT + 112 + 9 * 8, 0x2300); /* tls */
    pe_put32(b, PE_OPT + 112 + 9 * 8 + 4, 0x28);
    pe_section(b, 0, ".text", 0x180, 0x1000, 0x200, 0x400, 0x60000020u);
    pe_section(b, 1, ".rdata", 0x400, 0x2000, 0x400, 0x600, 0x40000040u);
    pe_section(b, 2, ".data", 0x2000, 0x3000, 0x200, 0xa00, 0xc0000040u);
    pe_put32(b, PE_RDATA(0x2000), 0x2040);
    pe_put32(b, PE_RDATA(0x200c), 0x20a0);
    pe_put32(b, PE_RDATA(0x2010), 0x2060);
    pe_put64(b, PE_RDATA(0x2040), 0x2080);
    pe_put64(b, PE_RDATA(0x2048), 0x800000000000002aULL);
    pe_put64(b, PE_RDATA(0x2060), 0x2080);
    pe_put64(b, PE_RDATA(0x2068), 0x800000000000002aULL);
    pe_put16(b, PE_RDATA(0x2080), 0);
    memcpy(b + PE_RDATA(0x2082), "WriteFile", 10);
    memcpy(b + PE_RDATA(0x20a0), "kernel32.dll", 13);
    pe_put32(b, PE_RDATA(0x210c), 0x20a0);
    pe_put32(b, PE_RDATA(0x2110), 1);
    pe_put32(b, PE_RDATA(0x2114), 2);
    pe_put32(b, PE_RDATA(0x2118), 1);
    pe_put32(b, PE_RDATA(0x211c), 0x2140);
    pe_put32(b, PE_RDATA(0x2120), 0x2150);
    pe_put32(b, PE_RDATA(0x2124), 0x2158);
    pe_put32(b, PE_RDATA(0x2140), 0x1010);
    pe_put32(b, PE_RDATA(0x2144), 0x1020);
    pe_put32(b, PE_RDATA(0x2150), 0x2160);
    pe_put16(b, PE_RDATA(0x2158), 0);
    memcpy(b + PE_RDATA(0x2160), "AlphaFunc", 10);
    pe_put32(b, PE_RDATA(0x2200), 0x2000);
    pe_put32(b, PE_RDATA(0x2204), 12);
    pe_put16(b, PE_RDATA(0x2208), (10 << 12) | 0x100);
    pe_put16(b, PE_RDATA(0x220a), 0);
}

static int pe_cb_count(void *ctx, uint32_t rva, int type)
{
    (void)rva; (void)type;
    (*(long *)ctx)++;
    return 0;
}
static int pe_thunk_cb(void *ctx, uint32_t iat, const char *name,
                       uint16_t ordinal, int by_ordinal)
{
    (void)iat; (void)ordinal; (void)by_ordinal;
    if (name && strlen(name) > 256)
        return 99;
    (*(long *)ctx)++;
    return 0;
}
typedef struct {
    const uint8_t *buf;
    uint64_t size;
    const pe32_info_t *info;
    const pe32_section_t *secs;
    long dlls, thunks;
    int bad;
} pe_walk_t;
static int pe_dll_cb(void *ctx, const pe32_import_dll_t *dll)
{
    pe_walk_t *w = ctx;
    w->dlls++;
    if (!dll->dll_name || strlen(dll->dll_name) > 256)
        w->bad = 1;
    int rc = pe32_import_thunk_foreach(w->buf, w->size, w->info,
                                       w->secs, dll, pe_thunk_cb,
                                       &w->thunks);
    if (rc > 0)
        w->bad = 1; /* only our 99 or negative errors may surface */
    return 0;
}

static void fuzz_pe(long iters)
{
    static uint8_t seed[PE_BUFSZ];
    pe_seed(seed);
    long accepted = 0, walked = 0;
    int bad = 0;
    for (long it = 0; it < iters && !bad; it++) {
        uint64_t size = PE_BUFSZ;
        if (rnd_below(8) == 0)
            size = rnd_below(PE_BUFSZ);
        uint8_t *buf = malloc(size ? size : 1);
        if (!buf) { bad = 1; break; }
        memcpy(buf, seed, size);
        if (size)
            mutate_from(buf, size, size < 0x400 ? size : 0x400,
                        it % 3 == 0 ? 0x188 : 0);
        pe32_info_t info;
        pe32_section_t secs[PE32_MAX_SECTIONS];
        int rc = pe32_parse(buf, size, &info, secs);
        if (rc == 0) {
            accepted++;
            if (info.section_count < 1 ||
                info.section_count > PE32_MAX_SECTIONS ||
                info.image_size > PE32_MAX_IMAGE_SIZE)
                bad = 1;
            for (uint32_t i = 0; i < info.section_count && !bad; i++) {
                if ((secs[i].chars & PE32_SCN_MEM_WRITE) &&
                    (secs[i].chars & PE32_SCN_MEM_EXECUTE))
                    bad = 1; /* W+X */
                if (secs[i].raw_size &&
                    ((uint64_t)secs[i].raw_ptr + secs[i].raw_size > size))
                    bad = 1;
                if (!memchr(secs[i].name, '\0', sizeof(secs[i].name)))
                    bad = 1;
            }
            if (bad) {
                printf("FAIL pe-invariant iter=%ld\n", it);
                free(buf);
                break;
            }
            /* Deep walks on accepted images: reloc/import/export
             * parsers see the same hostile bytes. */
            long relocs = 0;
            (void)pe32_reloc_foreach(buf, size, &info, secs,
                                     pe_cb_count, &relocs);
            pe_walk_t w = { buf, size, &info, secs, 0, 0, 0 };
            (void)pe32_import_foreach(buf, size, &info, secs,
                                      pe_dll_cb, &w);
            uint32_t func = 0;
            (void)pe32_export_lookup(buf, size, &info, secs,
                                     "AlphaFunc", &func);
            (void)pe32_export_lookup_ordinal(
                buf, size, &info, secs,
                (uint32_t)interesting[rnd_below(N_INTERESTING)], &func);
            uint32_t off = 0;
            uint32_t rva = (uint32_t)rnd();
            uint32_t len = (uint32_t)interesting[rnd_below(N_INTERESTING)];
            if (pe32_rva_to_offset(&info, secs, rva, len, &off) == 0 &&
                (uint64_t)off + len > size) {
                printf("FAIL pe-rva-range iter=%ld\n", it);
                bad = 1;
            }
            if (w.bad) {
                printf("FAIL pe-walk iter=%ld\n", it);
                bad = 1;
            }
            walked++;
        } else if (rc > -1 || rc < -27) {
            printf("FAIL pe-errcode iter=%ld rc=%d\n", it, rc);
            bad = 1;
        }
        free(buf);
    }
    printf("FUZZ pe32 mutations=%ld accepted=%ld walked=%ld\n",
           iters, accepted, walked);
    CHECK("fuzz-pe32-no-crash-invariants", !bad);
    CHECK("fuzz-pe32-seeds-reach-accept", accepted > 0);
}

/* ================= TushiFS ================= */
#define TFS_BYTES (1024u * 1024u) /* 256 blocks: minimum geometry */
typedef struct {
    uint8_t *data;
    uint64_t sectors;
} ramdisk_t;
static int ram_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    ramdisk_t *r = ctx;
    if (lba > r->sectors || count > r->sectors - lba)
        return -1;
    memcpy(buf, r->data + lba * 512u, (size_t)count * 512u);
    return 0;
}
static int ram_write(void *ctx, uint64_t lba, uint32_t count,
                     const void *buf)
{
    ramdisk_t *r = ctx;
    if (lba > r->sectors || count > r->sectors - lba)
        return -1;
    memcpy(r->data + lba * 512u, buf, (size_t)count * 512u);
    return 0;
}
static int ram_flush(void *ctx) { (void)ctx; return 0; }
static blockdev_t ram_dev(ramdisk_t *r)
{
    blockdev_t dev;
    dev.ctx = r;
    dev.sector_count = r->sectors;
    dev.read = ram_read;
    dev.write = ram_write;
    dev.flush = ram_flush;
    return dev;
}
static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static int list_cb(void *ctx, const char *name, int is_dir, uint64_t size)
{
    (void)is_dir; (void)size;
    if (!name || strlen(name) > TUSHIFS_NAME_MAX)
        return 99;
    (*(long *)ctx)++;
    return 0;
}

/* Probe a mounted (possibly mutated) filesystem read-only. */
static int tfs_probe(tushifs_t *fs)
{
    tushifs_stat_t st;
    long entries = 0;
    uint8_t buf[8192];
    uint64_t got = 0;
    int rc;
    if (tushifs_free_blocks(fs) > tushifs_total_blocks(fs))
        return 0;
    rc = tushifs_stat(fs, "/", &st);
    if (rc == 0 && !st.is_dir)
        return 0;
    rc = tushifs_list(fs, "/", list_cb, &entries);
    if (rc == 99)
        return 0;
    entries = 0;
    (void)tushifs_list(fs, "/dir", list_cb, &entries);
    if (entries < 0)
        return 0;
    got = ~(uint64_t)0;
    rc = tushifs_read(fs, "/big", 0, buf, sizeof(buf), &got);
    if (rc == 0 && got > sizeof(buf))
        return 0;
    got = ~(uint64_t)0;
    rc = tushifs_read(fs, "/dir/file", 4000, buf, sizeof(buf), &got);
    if (rc == 0 && got > sizeof(buf))
        return 0;
    (void)tushifs_stat(fs, "/big", &st);
    (void)tushifs_stat(fs, "/no/such/path", &st);
    return 1;
}

/* Write probe on a private copy: allocator/bitmap paths against
 * mutated metadata, then remount the result. */
static int tfs_write_probe(const uint8_t *image)
{
    uint8_t *copy = malloc(TFS_BYTES);
    if (!copy)
        return 0;
    memcpy(copy, image, TFS_BYTES);
    ramdisk_t ram = { copy, TFS_BYTES / 512u };
    blockdev_t dev = ram_dev(&ram);
    static tushifs_t fs;
    int ok = 1;
    if (tushifs_mount(&fs, &dev) == 0) {
        uint8_t data[5000];
        memset(data, 0x5a, sizeof(data));
        uint64_t wrote = 0;
        (void)tushifs_create(&fs, "/probe", 0);
        int rc = tushifs_write(&fs, "/probe", 0, data,
                               sizeof(data), &wrote);
        if (rc == 0 && wrote != sizeof(data))
            ok = 0;
        (void)tushifs_truncate(&fs, "/probe", 100);
        (void)tushifs_unlink(&fs, "/probe");
        (void)tushifs_unlink(&fs, "/big");
        static tushifs_t fs2;
        if (tushifs_mount(&fs2, &dev) == 0 && !tfs_probe(&fs2))
            ok = 0;
    }
    free(copy);
    return ok;
}

static void fuzz_tushifs(long iters)
{
    uint8_t *image = calloc(1, TFS_BYTES);
    if (!image) {
        CHECK("fuzz-tushifs-seed", 0);
        return;
    }
    ramdisk_t ram = { image, TFS_BYTES / 512u };
    blockdev_t dev = ram_dev(&ram);
    static tushifs_t fs;
    int seed_ok = tushifs_format(&dev) == 0 &&
                  tushifs_mount(&fs, &dev) == 0;
    if (seed_ok) {
        static uint8_t big[60000]; /* > 12 direct blocks: indirect */
        for (size_t i = 0; i < sizeof(big); i++)
            big[i] = (uint8_t)(i * 131u);
        uint64_t wrote = 0;
        seed_ok = tushifs_create(&fs, "/dir", 1) == 0 &&
                  tushifs_create(&fs, "/dir/file", 0) == 0 &&
                  tushifs_create(&fs, "/big", 0) == 0 &&
                  tushifs_write(&fs, "/big", 0, big, sizeof(big),
                                &wrote) == 0 &&
                  tushifs_write(&fs, "/dir/file", 0, big, 5000,
                                &wrote) == 0;
    }
    CHECK("fuzz-tushifs-seed", seed_ok);
    if (!seed_ok) {
        free(image);
        return;
    }
    /* Metadata regions from the superblock itself. */
    uint32_t bitmap_start = rd32le(image + 20);
    uint32_t inode_start = rd32le(image + 28);
    uint32_t inode_blocks = rd32le(image + 32);
    uint32_t data_start = rd32le(image + 40);
    uint64_t meta_end = (uint64_t)data_start * 4096u;

    long mounted = 0, write_probes = 0;
    int bad = 0;
    /* Undo log: mutated bytes are restored after each iteration,
     * so every input is seed + one mutation batch. */
    struct { uint64_t off; uint8_t val; } undo[64];
    for (long it = 0; it < iters && !bad; it++) {
        int nundo = 0;
        int nmut = 1 + (int)rnd_below(6);
        for (int m = 0; m < nmut; m++) {
            /* Bias to metadata; sometimes hit the live data
             * blocks (root dir, file data, indirect block). */
            uint64_t off;
            if (rnd_below(4)) {
                off = rnd_below(meta_end);
            } else {
                uint64_t live = (uint64_t)(data_start + 64) * 4096u;
                if (live > TFS_BYTES)
                    live = TFS_BYTES;
                off = rnd_below(live);
            }
            if (nundo < 64) {
                undo[nundo].off = off;
                undo[nundo].val = image[off];
                nundo++;
            }
            image[off] = (uint8_t)rnd();
            if (rnd_below(4) == 0 && off + 4 <= TFS_BYTES) {
                for (int k = 1; k < 4 && nundo < 64; k++) {
                    undo[nundo].off = off + (uint64_t)k;
                    undo[nundo].val = image[off + k];
                    nundo++;
                }
                wr32le(image + off,
                       (uint32_t)interesting[rnd_below(N_INTERESTING)]);
            }
        }
        /* Half the time repair the checksum of the structure we
         * hit, so mount reaches the deeper consistency checks
         * instead of stopping at CRC. */
        if (rnd_below(2) == 0) {
            uint64_t off = undo[0].off;
            if (off < 4096) { /* superblock CRC at 56 */
                uint8_t saved[4];
                memcpy(saved, image + 56, 4);
                memset(image + 56, 0, 4);
                uint32_t crc = tushifs_crc32(image, 4096);
                memcpy(image + 56, saved, 4);
                if (nundo + 4 <= 64) {
                    for (int k = 0; k < 4; k++) {
                        undo[nundo].off = 56 + (uint64_t)k;
                        undo[nundo].val = image[56 + k];
                        nundo++;
                    }
                    wr32le(image + 56, crc);
                }
            } else if (off >= (uint64_t)inode_start * 4096u &&
                       off < (uint64_t)(inode_start + inode_blocks) *
                                 4096u) {
                uint64_t ino = off & ~127ULL; /* 128-byte inode */
                uint8_t saved[4];
                memcpy(saved, image + ino + 68, 4);
                memset(image + ino + 68, 0, 4);
                uint32_t crc = tushifs_crc32(image + ino, 128);
                memcpy(image + ino + 68, saved, 4);
                if (nundo + 4 <= 64) {
                    for (int k = 0; k < 4; k++) {
                        undo[nundo].off = ino + 68 + (uint64_t)k;
                        undo[nundo].val = image[ino + 68 + k];
                        nundo++;
                    }
                    wr32le(image + ino + 68, crc);
                }
            }
            (void)bitmap_start;
        }
        static tushifs_t mfs;
        int rc = tushifs_mount(&mfs, &dev);
        if (rc == 0) {
            mounted++;
            if (!tfs_probe(&mfs)) {
                printf("FAIL tushifs-probe iter=%ld\n", it);
                bad = 1;
            } else if (it % 16 == 0) {
                write_probes++;
                if (!tfs_write_probe(image)) {
                    printf("FAIL tushifs-write-probe iter=%ld\n", it);
                    bad = 1;
                }
            }
        } else if (rc > -1 || rc < -11) {
            printf("FAIL tushifs-errcode iter=%ld rc=%d\n", it, rc);
            bad = 1;
        }
        for (int u = nundo - 1; u >= 0; u--)
            image[undo[u].off] = undo[u].val;
    }
    printf("FUZZ tushifs mutations=%ld mounted=%ld write_probes=%ld\n",
           iters, mounted, write_probes);
    CHECK("fuzz-tushifs-no-crash-invariants", !bad);
    CHECK("fuzz-tushifs-seeds-reach-mount", mounted > 0);
    free(image);
}

/* ================= path_resolve / interp / overlap ================= */
static void fuzz_path(long iters)
{
    static const char *comps[] = {
        "a", "bb", ".", "..", "...", "etc", "ld-tushi.so.1",
        "a b", "x-y_z+1", "", "verylongcomponentnamethatexceeds",
    };
    int bad = 0;
    long resolved = 0;
    for (long it = 0; it < iters && !bad; it++) {
        char base[128] = "", path[256] = "", out[160];
        int nb = (int)rnd_below(3);
        for (int i = 0; i < nb; i++) {
            strcat(base, "/");
            strcat(base, comps[3 + rnd_below(4)]); /* never . or .. */
        }
        if (rnd() & 1)
            strcat(path, "/");
        int np = 1 + (int)rnd_below(6);
        for (int i = 0; i < np; i++) {
            if (i)
                strcat(path, rnd_below(4) ? "/" : "//");
            strcat(path, comps[rnd_below(sizeof(comps) /
                                         sizeof(comps[0]))]);
        }
        if (rnd_below(4) == 0)
            strcat(path, "/");
        int cap = 2 + (int)rnd_below(150);
        if (cap > (int)sizeof(out))
            cap = (int)sizeof(out);
        memset(out, 0xaa, sizeof(out));
        int rc = tushi_path_resolve(base, path, out, cap);
        if (rc == 0) {
            resolved++;
            size_t len = strlen(out);
            if (out[0] != '/' || len >= (size_t)cap ||
                strstr(out, "//") || strstr(out, "/./") ||
                strstr(out, "/../") ||
                (len > 1 && out[len - 1] == '/') ||
                (len >= 2 && strcmp(out + len - 2, "/.") == 0) ||
                (len >= 3 && strcmp(out + len - 3, "/..") == 0)) {
                printf("FAIL path-invariant iter=%ld base=%s path=%s "
                       "out=%s cap=%d\n", it, base, path, out, cap);
                bad = 1;
            }
        } else if (rc != -1 && rc != -2) {
            printf("FAIL path-errcode iter=%ld rc=%d\n", it, rc);
            bad = 1;
        }
        /* interp policy on the same generated string */
        if (elf64_interp_path_ok(path)) {
            if (path[0] != '/' || strstr(path, "//") ||
                strstr(path, "/../") || strlen(path) > 63) {
                printf("FAIL interp-invariant iter=%ld path=%s\n",
                       it, path);
                bad = 1;
            }
        }
    }
    printf("FUZZ path_resolve mutations=%ld resolved=%ld\n",
           iters, resolved);
    CHECK("fuzz-path-resolve-invariants", !bad);
    CHECK("fuzz-path-resolve-reaches-ok", resolved > 0);

    /* page-range overlap vs brute-force page sets (small ranges,
     * plus wrap cases that must report overlap/refusal). */
    bad = 0;
    for (long it = 0; it < iters / 4 && !bad; it++) {
        uint64_t a_lo = rnd_below(0x8000), a_hi = a_lo + rnd_below(0x4000);
        uint64_t b_lo = rnd_below(0x8000), b_hi = b_lo + rnd_below(0x4000);
        int expect = 0;
        if (a_lo < a_hi && b_lo < b_hi) {
            uint64_t a0 = a_lo & ~0xfffULL, b0 = b_lo & ~0xfffULL;
            uint64_t a1 = (a_hi + 0xfff) & ~0xfffULL;
            uint64_t b1 = (b_hi + 0xfff) & ~0xfffULL;
            expect = a0 < b1 && b0 < a1;
        }
        if (elf64_page_ranges_overlap(a_lo, a_hi, b_lo, b_hi) != expect)
            bad = 1;
    }
    if (!elf64_page_ranges_overlap(0, 0x1000,
                                   0xfffffffffffff000ULL,
                                   0xffffffffffffffffULL))
        bad = 1; /* rounding wrap must refuse */
    CHECK("fuzz-page-overlap-vs-bruteforce", !bad);
}

/* ================= sockaddr (IPC/socket, audit swarm2 G) ===== */
static void fuzz_sockaddr(long iters)
{
    static const char *unix_seeds[] = {
        "/run/user/1000/wayland-0", "/home/ipctest/sock", "/tmp/x",
    };
    long accepted = 0;
    int bad = 0;
    for (long it = 0; it < iters && !bad; it++) {
        uint8_t buf[160];
        memset(buf, 0, sizeof(buf));
        uint32_t len;
        switch (it % 3) {
        case 0: { /* unix pathname */
            const char *p = unix_seeds[rnd_below(3)];
            buf[0] = 1;
            size_t n = strlen(p);
            memcpy(buf + 2, p, n + 1);
            len = (uint32_t)(2 + n + 1);
            break;
        }
        case 1: /* unix abstract */
            buf[0] = 1;
            memcpy(buf + 3, "tushi-abstract", 15);
            len = 2 + 1 + 14;
            break;
        default: /* inet 127.0.0.1:8080 */
            buf[0] = 2;
            buf[2] = 8080 >> 8; buf[3] = 8080 & 0xff;
            buf[4] = 127; buf[7] = 1;
            len = 16;
            break;
        }
        mutate_from(buf, sizeof(buf), 24, 0);
        if (rnd_below(4) == 0)
            len = (uint32_t)rnd_below(145); /* hostile addrlen */
        ipc_sockaddr_t a;
        int64_t rc = ipc_parse_addr(buf, len, &a);
        if (rc == 0) {
            accepted++;
            if ((a.family != 1 && a.family != 2) ||
                !memchr(a.path, '\0', sizeof(a.path)) ||
                (a.family == 1 && a.path[0] == '\0'))
                bad = 1;
            /* format -> parse round-trip must be stable */
            uint8_t out[2 + IPC_PATH_KEY_MAX];
            uint32_t olen = ipc_format_addr(&a, out, sizeof(out));
            ipc_sockaddr_t b;
            if (olen > sizeof(out) ||
                ipc_parse_addr(out, olen, &b) != 0 ||
                b.family != a.family || b.abstract != a.abstract ||
                strcmp(b.path, a.path) != 0 ||
                (a.family == 2 &&
                 (b.ip != a.ip || b.port != a.port)))
                bad = 1;
            /* truncated format cap must not overrun */
            uint8_t small[8];
            memset(small, 0xaa, sizeof(small));
            (void)ipc_format_addr(&a, small,
                                  (uint32_t)rnd_below(9));
        } else if (rc != -22 && rc != -36 && rc != -97) {
            printf("FAIL sockaddr-errcode iter=%ld rc=%lld\n",
                   it, (long long)rc);
            bad = 1;
        }
        if (bad)
            printf("FAIL sockaddr-invariant iter=%ld len=%u\n",
                   it, len);
    }
    printf("FUZZ sockaddr mutations=%ld accepted=%ld\n",
           iters, accepted);
    CHECK("fuzz-sockaddr-invariants", !bad);
    CHECK("fuzz-sockaddr-reaches-ok", accepted > 0);
}

/* ================= /proc + /dev syntax (audit swarm2 G) ===== */
static void fuzz_proc_dev(long iters)
{
    static const char *seeds[] = {
        "/proc", "/proc/self", "/proc/self/cmdline",
        "/proc/1/stat", "/proc/1000/status", "/proc/meminfo",
        "/proc/cpuinfo", "/proc/uptime", "/proc/version",
        "/proc/mounts", "/proc/99999999999999999/stat",
        "/proc/self/exe", "/proc//stat", "/proc/0/stat",
    };
    static const char *devs[] = {
        "null", "zero", "full", "random", "urandom", "tty",
        "nul", "nullx", "", "tty0",
    };
    long accepted = 0;
    int bad = 0;
    for (long it = 0; it < iters && !bad; it++) {
        char path[128];
        const char *seed = seeds[rnd_below(sizeof(seeds) /
                                           sizeof(seeds[0]))];
        size_t n = strlen(seed);
        memcpy(path, seed, n + 1);
        /* mutate suffix half the time (keep /proc prefix so the
         * parser's precondition holds), whole string otherwise
         * but then re-force the prefix the VFS guarantees */
        mutate_from((uint8_t *)path, n, n, (it & 1) ? 5 : 0);
        memcpy(path, "/proc", 5);
        path[n] = '\0';
        for (size_t i = 0; i < n; i++)
            if (path[i] == '\0')
                path[i] = 'x';
        procfs_syntax_t ref;
        int self_pid = (int)rnd_below(2000);
        int rc = procfs_parse_syntax(path, self_pid, &ref);
        if (rc == 0) {
            accepted++;
            if (ref.kind < 0 || ref.kind > PROCFS_K_GLOBAL)
                bad = 1;
            if (ref.kind == PROCFS_K_GLOBAL &&
                (ref.file < PROCFS_F_MEMINFO ||
                 ref.file > PROCFS_F_MOUNTS))
                bad = 1;
            if (ref.kind == PROCFS_K_PIDFILE &&
                (ref.file < 0 || ref.file > PROCFS_F_STATUS ||
                 ref.pid <= 0))
                bad = 1;
            if (ref.kind == PROCFS_K_PIDDIR && ref.pid <= 0)
                bad = 1;
        } else if (rc != -5 && rc != -10) {
            printf("FAIL proc-errcode iter=%ld rc=%d path=%s\n",
                   it, rc, path);
            bad = 1;
        }
        /* devfs lookup on a mutated name */
        char name[32];
        const char *d = devs[rnd_below(sizeof(devs) /
                                       sizeof(devs[0]))];
        size_t dn = strlen(d);
        memcpy(name, d, dn + 1);
        if (dn)
            mutate_from((uint8_t *)name, dn, dn, 0);
        int dlen = (int)rnd_below(12);
        int id = devfs_lookup(name, dlen);
        if (id >= DEV_COUNT)
            bad = 1;
        if (id >= 0 &&
            (dlen != (int)strlen(devfs_table[id].name) ||
             memcmp(name, devfs_table[id].name, (size_t)dlen) != 0))
            bad = 1;
        if (bad)
            printf("FAIL proc-dev-invariant iter=%ld path=%s\n",
                   it, path);
    }
    printf("FUZZ proc-dev mutations=%ld accepted=%ld\n",
           iters, accepted);
    CHECK("fuzz-proc-dev-invariants", !bad);
    CHECK("fuzz-proc-dev-reaches-ok", accepted > 0);
}

/* ================= Wayland wire (audit swarm2 G) ============ */
static uint8_t wl_out[65536];
static uint32_t wl_out_len;
static int wl_bad_action;
static void wl_fuzz_send(void *user, const uint8_t *data,
                         uint32_t len)
{
    (void)user;
    if (wl_out_len + len > sizeof(wl_out)) {
        wl_bad_action = 1;
        return;
    }
    memcpy(wl_out + wl_out_len, data, len);
    wl_out_len += len;
}
static int wl_fuzz_action(void *user, const wl_action_t *act)
{
    (void)user;
    if (!memchr(act->title, '\0', sizeof(act->title)))
        wl_bad_action = 1;
    for (int i = 0; act->title[i]; i++)
        if ((uint8_t)act->title[i] < 0x20 ||
            (uint8_t)act->title[i] == 0x7f)
            wl_bad_action = 1; /* sanitised titles only */
    if (act->type == WL_ACT_MAP || act->type == WL_ACT_PRESENT) {
        if (act->w <= 0 || act->h <= 0 || act->stride < act->w ||
            act->format > 1)
            wl_bad_action = 1;
        /* geometry arithmetic the desktop relies on must not
         * overflow 64-bit */
        __uint128_t need = (__uint128_t)act->offset +
            (__uint128_t)(uint32_t)act->stride * 4 *
                (uint32_t)(act->h - 1) +
            (__uint128_t)(uint32_t)act->w * 4;
        if (need > ( (__uint128_t)1 << 62))
            wl_bad_action = 1;
    }
    return 0;
}
typedef struct { uint8_t buf[2048]; uint32_t len; } wl_seed_t;
static void ws_begin(wl_seed_t *m, uint32_t id, uint16_t op)
{
    uint32_t hdr2 = op;
    memcpy(m->buf + m->len, &id, 4);
    memcpy(m->buf + m->len + 4, &hdr2, 4);
    m->len += 8;
    m->buf[m->len - 8 + 4] = (uint8_t)op; /* opcode slot marker */
}
static void ws_u32(wl_seed_t *m, uint32_t v)
{
    memcpy(m->buf + m->len, &v, 4);
    m->len += 4;
}
static void ws_string(wl_seed_t *m, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    ws_u32(m, n);
    uint32_t padded = (n + 3) & ~3u;
    memset(m->buf + m->len, 0, padded);
    memcpy(m->buf + m->len, s, n);
    m->len += padded;
}
/* Fix up message sizes: seed is built message by message with
 * ws_end() patching the size field of the last message. */
static uint32_t ws_msg_start;
static void ws_start(wl_seed_t *m, uint32_t id, uint16_t op)
{
    ws_msg_start = m->len;
    ws_begin(m, id, op);
}
static void ws_end(wl_seed_t *m)
{
    uint32_t size = m->len - ws_msg_start;
    uint16_t op;
    memcpy(&op, m->buf + ws_msg_start + 4, 2);
    uint32_t hdr2 = (size << 16) | op;
    memcpy(m->buf + ws_msg_start + 4, &hdr2, 4);
}
static uint32_t wl_seed_build(uint8_t *out)
{
    wl_seed_t m;
    m.len = 0;
    ws_start(&m, 1, 1); ws_u32(&m, 2); ws_end(&m); /* registry */
    struct { uint32_t name; const char *iface; uint32_t ver, id; }
    binds[] = {
        {1, "wl_compositor", 4, 3}, {2, "wl_shm", 1, 4},
        {3, "xdg_wm_base", 2, 5}, {4, "wl_seat", 2, 6},
    };
    for (int i = 0; i < 4; i++) {
        ws_start(&m, 2, 0);
        ws_u32(&m, binds[i].name);
        ws_string(&m, binds[i].iface);
        ws_u32(&m, binds[i].ver);
        ws_u32(&m, binds[i].id);
        ws_end(&m);
    }
    ws_start(&m, 3, 0); ws_u32(&m, 8); ws_end(&m);   /* surface */
    ws_start(&m, 5, 1); ws_u32(&m, 9); ws_u32(&m, 8); ws_end(&m);
    ws_start(&m, 9, 1); ws_u32(&m, 10); ws_end(&m);  /* toplevel */
    ws_start(&m, 10, 2); ws_string(&m, "FuzzTitle\nX"); ws_end(&m);
    ws_start(&m, 9, 4); ws_u32(&m, 1); ws_end(&m);   /* ack (maybe) */
    ws_start(&m, 4, 0); ws_u32(&m, 11);
    ws_u32(&m, 480 * 320 * 4); ws_end(&m);           /* pool */
    ws_start(&m, 11, 0);
    ws_u32(&m, 12); ws_u32(&m, 0); ws_u32(&m, 480);
    ws_u32(&m, 320); ws_u32(&m, 480 * 4); ws_u32(&m, 1);
    ws_end(&m);                                      /* buffer */
    ws_start(&m, 8, 1); ws_u32(&m, 12); ws_u32(&m, 0);
    ws_u32(&m, 0); ws_end(&m);                       /* attach */
    ws_start(&m, 8, 3); ws_u32(&m, 13); ws_end(&m);  /* frame */
    ws_start(&m, 8, 6); ws_end(&m);                  /* commit */
    ws_start(&m, 1, 0); ws_u32(&m, 14); ws_end(&m);  /* sync */
    memcpy(out, m.buf, m.len);
    return m.len;
}
static void fuzz_wayland(long iters)
{
    static uint8_t seed[2048];
    uint32_t seed_len = wl_seed_build(seed);
    long alive = 0;
    int bad = 0;
    for (long it = 0; it < iters && !bad; it++) {
        static wl_server_t srv;
        /* Designated: WAYLAND2 added send_fd/keymap/selection
         * callbacks; NULL here exercises the declared
         * no-keymap/no-clipboard-transfer paths under fuzz. */
        wl_host_t host = {.user = NULL, .send = wl_fuzz_send,
                          .action = wl_fuzz_action};
        wl_server_init(&srv, &host);
        wl_out_len = 0;
        wl_bad_action = 0;
        uint8_t buf[2048];
        memcpy(buf, seed, seed_len);
        uint32_t len = seed_len;
        if (rnd_below(8) == 0)
            len = (uint32_t)rnd_below(seed_len + 1);
        if (len)
            mutate_from(buf, len, len < 256 ? len : 256, 0);
        if (rnd_below(2))
            wl_server_feed_fd(&srv, 42);
        /* feed in random chunks (fragmentation) */
        uint32_t off = 0;
        while (off < len) {
            uint32_t chunk = 1 + (uint32_t)rnd_below(64);
            if (chunk > len - off)
                chunk = len - off;
            wl_server_feed(&srv, buf + off, chunk);
            off += chunk;
        }
        wl_server_presented(&srv, 1000);
        wl_server_ping(&srv);
        wl_server_configure(&srv, 320, 240);
        if (!wl_server_dead(&srv))
            alive++;
        if (wl_bad_action)
            bad = 1;
        /* server output must be well-formed wire messages */
        uint32_t o = 0;
        while (o + 8 <= wl_out_len) {
            uint32_t hdr2;
            memcpy(&hdr2, wl_out + o + 4, 4);
            uint32_t size = hdr2 >> 16;
            if (size < 8 || (size & 3) || o + size > wl_out_len) {
                bad = 1;
                break;
            }
            o += size;
        }
        if (o != wl_out_len)
            bad = 1;
        if (bad)
            printf("FAIL wayland-invariant iter=%ld len=%u\n",
                   it, len);
    }
    printf("FUZZ wayland-wire mutations=%ld alive=%ld\n",
           iters, alive);
    CHECK("fuzz-wayland-wire-invariants", !bad);
    CHECK("fuzz-wayland-wire-reaches-ok", alive > 0);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        g_scale = atol(argv[1]);
        if (g_scale < 1)
            g_scale = 1;
        if (g_scale > 1000)
            g_scale = 1000;
    }
    /* Declared counts at scale 1 (CI): 200k ELF + 200k PE +
     * 20k TushiFS mounts + 200k path + 100k sockaddr +
     * 100k proc/dev + 100k wayland-wire = 920k mutated inputs. */
    fuzz_elf(200000L * g_scale);
    fuzz_pe(200000L * g_scale);
    fuzz_tushifs(20000L * g_scale);
    fuzz_path(200000L * g_scale);
    fuzz_sockaddr(100000L * g_scale);
    fuzz_proc_dev(100000L * g_scale);
    fuzz_wayland(100000L * g_scale);
    printf("FUZZ-HOST PASS=%d FAIL=%d\n", passed, failed);
    return failed ? 1 : 0;
}
