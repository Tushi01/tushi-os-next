/* Ring-3 processes (M3-M6). See process.h.
 *
 * Loaders: ELF64 (native/Linux) and PE32+ (Windows) from TushiFS,
 * plus the M3 embedded-ELF path for kernel self-tests. Parsing and
 * validation live in exec/elf64.c and exec/pe32.c (pure, host
 * tested); this file owns address spaces, frame accounting and
 * the initial user stack / PEB / TEB construction.
 */
#include <stddef.h>
#include "process.h"
#include "kernel.h"
#include "hal.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "vfs.h"
#include "elf64.h"
#include "pe32.h"
#include "tushi/syscall.h"

#define PAGE 4096ULL
#define USER_STACK_TOP 0x00007FFFFFFFE000ULL
#define USER_STACK_PAGES 8u
#define MMAP_BASE 0x0000700000000000ULL
#define MMAP_LIMIT 0x00007F0000000000ULL
#define WIN_REGION 0x00007FFF00000000ULL
#define WIN_TEB (WIN_REGION)
#define WIN_PEB (WIN_REGION + 0x10000ULL)
#define WIN_PARAMS (WIN_REGION + 0x20000ULL)
#define WIN_HEAP (WIN_REGION + 0x30000ULL)
#define WIN_HEAP_PAGES 16u /* 64 KiB process heap arena */
#define EXEC_SCRATCH 0xFFFFC00000000000ULL
#define EXEC_SCRATCH_DLL (EXEC_SCRATCH + 0x800000ULL)
#define EXEC_IMAGE_MAX (4ULL * 1024 * 1024)
#define ELF_DYN_BIAS 0x10000000ULL

_Noreturn void enter_user(uint64_t rip, uint64_t rsp, uint64_t arg,
                          uint64_t arg2);

static process_t g_procs[TASK_MAX];
static mutex_t g_exec_mutex; /* serializes scratch + loaders */

static int proc_track(process_t *p, uint64_t pa)
{
    if (p->frame_count >= PROCESS_MAX_FRAMES)
        return -1;
    p->frames[p->frame_count++] = pa;
    return 0;
}

static void proc_untrack_free(process_t *p, uint64_t pa)
{
    for (int i = 0; i < p->frame_count; i++) {
        if (p->frames[i] == pa) {
            p->frames[i] = 0;
            frame_free(pa);
            return;
        }
    }
    /* Not tracked (should not happen): free anyway to avoid a
     * leak, accounting tests will catch the double count. */
    frame_free(pa);
}

static void *proc_p2v(uint64_t pa, void *ctx)
{
    (void)ctx;
    return phys_ptr(pa);
}
static uint64_t proc_alloc_table(void *ctx)
{
    process_t *p = ctx;
    uint64_t pa = frame_alloc_zero();
    if (!pa || proc_track(p, pa) != 0) {
        if (pa)
            frame_free(pa);
        return 0;
    }
    return pa;
}

static void proc_vmm(process_t *p, vmm_t *v)
{
    v->pml4_phys = p->pml4_phys;
    v->phys_to_virt = proc_p2v;
    v->alloc_frame = proc_alloc_table;
    v->ctx = p;
}

/* Map one fresh zeroed user page. Returns 0 or -TUSHI_ENOMEM /
 * -TUSHI_EINVAL (already mapped). */
static int map_user_page(process_t *p, vmm_t *v, uint64_t va,
                         uint64_t flags)
{
    uint64_t pa = frame_alloc_zero();
    if (!pa || proc_track(p, pa) != 0) {
        if (pa)
            frame_free(pa);
        return -TUSHI_ENOMEM;
    }
    if (vmm_map(v, va, pa, flags) != 0) {
        proc_untrack_free(p, pa);
        return -TUSHI_EINVAL;
    }
    return 0;
}

static int map_user_range_n(process_t *p, vmm_t *v, uint64_t va,
                            uint64_t len, uint64_t flags,
                            uint64_t *mapped_out);
static int map_user_range(process_t *p, vmm_t *v, uint64_t va,
                          uint64_t len, uint64_t flags)
{
    uint64_t mapped = 0;
    return map_user_range_n(p, v, va, len, flags, &mapped);
}
static int map_user_range_n(process_t *p, vmm_t *v, uint64_t va,
                            uint64_t len, uint64_t flags,
                            uint64_t *mapped_out)
{
    uint64_t start = va & ~(PAGE - 1);
    uint64_t end = (va + len + PAGE - 1) & ~(PAGE - 1);
    *mapped_out = 0;
    for (uint64_t a = start; a < end; a += PAGE) {
        if (a >= TUSHI_USER_LIMIT)
            return -TUSHI_EINVAL;
        int rc = map_user_page(p, v, a, flags);
        if (rc != 0)
            return rc;
        (*mapped_out)++;
    }
    return 0;
}

/* Read/write bytes in the (not yet running) process address space
 * through the direct map, regardless of PTE permissions. Used by
 * the loaders for segment copy, relocations and IAT patching. */
static int proc_rw_bytes(process_t *p, uint64_t va, void *buf,
                         uint64_t len, int write)
{
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t done = 0;
    while (done < len) {
        uint64_t cur = va + done;
        uint64_t pte = 0;
        if (vmm_walk(&v, cur, &pte, NULL) != 0)
            return -1;
        uint64_t pa = (pte & VMM_ADDR_MASK) + (cur & (PAGE - 1));
        uint64_t chunk = PAGE - (cur & (PAGE - 1));
        if (chunk > len - done)
            chunk = len - done;
        if (write)
            memcpy(phys_ptr(pa), (const uint8_t *)buf + done,
                   (size_t)chunk);
        else
            memcpy((uint8_t *)buf + done, phys_ptr(pa),
                   (size_t)chunk);
        done += chunk;
    }
    return 0;
}
static int proc_write_bytes(process_t *p, uint64_t va, const void *buf,
                            uint64_t len)
{
    return proc_rw_bytes(p, va, (void *)buf, len, 1);
}
static int proc_read_bytes(process_t *p, uint64_t va, void *buf,
                           uint64_t len)
{
    return proc_rw_bytes(p, va, buf, len, 0);
}

static uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1) & ~(a - 1);
}

/* ---------------- ELF64 loading ---------------- */

/* Map PT_LOAD segments at bias+vaddr with W^X. Fills entry and
 * load range. PT_INTERP is reported by the parser; the caller
 * refuses it (no dynamic linker yet, declared). */
static int load_elf_image(process_t *p, const uint8_t *buf,
                          uint64_t size, uint64_t bias,
                          elf64_info_t *info_out, uint64_t *entry_out)
{
    elf64_segment_t segs[ELF64_MAX_SEGMENTS];
    int nseg = 0;
    if (elf64_parse(buf, size, info_out, segs, &nseg) != 0)
        return -TUSHI_ENOEXEC;
    vmm_t v;
    proc_vmm(p, &v);
    for (int i = 0; i < nseg; i++) {
        const elf64_segment_t *s = &segs[i];
        if (s->memsz == 0)
            continue;
        uint64_t va = bias + s->vaddr;
        if (!tushi_user_range_ok(va, s->memsz))
            return -TUSHI_ENOEXEC;
        /* No READ and no EXEC: non-present (PROT_NONE-like). */
        uint64_t flags = VMM_USER;
        if (s->flags & 5)
            flags |= VMM_PRESENT;
        if (s->flags & 2)
            flags |= VMM_WRITE;
        if (!(s->flags & 1))
            flags |= VMM_NX;
        int rc = map_user_range(p, &v, va, s->memsz, flags);
        if (rc != 0)
            return rc;
        if (s->filesz &&
            proc_write_bytes(p, va, buf + s->offset, s->filesz) != 0)
            return -TUSHI_ENOEXEC;
    }
    *entry_out = bias + info_out->entry;
    return 0;
}

/* ---------------- initial stack (SysV) ---------------- */

#define AUXV_AT_NULL 0
#define AUXV_AT_PHDR 3
#define AUXV_AT_PHENT 4
#define AUXV_AT_PHNUM 5
#define AUXV_AT_PAGESZ 6
#define AUXV_AT_ENTRY 9
#define AUXV_AT_UID 11
#define AUXV_AT_EUID 12
#define AUXV_AT_GID 13
#define AUXV_AT_EGID 14
#define AUXV_AT_RANDOM 25

static const char *const g_env[] = {
    "PATH=/bin", "TERM=serial", "HOME=/home", "USER=tushi", NULL
};

/* Build argc/argv/envp/auxv on the user stack. Returns initial
 * RSP (16-aligned, argc at [rsp]) or 0 on error. */
static uint64_t build_user_stack(process_t *p, int argc,
                                 const char *const *argv, int uid,
                                 int gid,
                                 const elf64_info_t *elf, uint64_t bias,
                                 uint64_t entry)
{
    static uint8_t buf[8192];
    uint64_t top = USER_STACK_TOP;
    uint64_t sp = top;
    /* Strings first, growing down from the top. We stage the whole
     * block in buf[] indexed from its end. */
    uint64_t off = sizeof(buf);
    uint64_t argv_va[16];
    uint64_t env_va[8];
    if (argc < 0 || argc > 15)
        return 0;
    /* AT_RANDOM bytes. */
    off -= 16;
    uint64_t rng = pit_ticks() * 0x9e3779b97f4a7c15ULL ^
                   (uint64_t)(uint32_t)p->task->id * 0xbf58476d1ce4e5b9ULL ^
                   0x2545f4914f6cdd1dULL;
    for (int i = 0; i < 16; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        buf[off + i] = (uint8_t)rng;
    }
    uint64_t random_va = top - (sizeof(buf) - off);
    int envc = 0;
    for (int i = 0; g_env[i]; i++)
        envc++;
    for (int i = envc - 1; i >= 0; i--) {
        uint64_t n = kstrlen(g_env[i]) + 1;
        if (n > off)
            return 0;
        off -= n;
        memcpy(buf + off, g_env[i], (size_t)n);
        env_va[i] = top - (sizeof(buf) - off);
    }
    for (int i = argc - 1; i >= 0; i--) {
        uint64_t n = kstrlen(argv[i]) + 1;
        if (n > off)
            return 0;
        off -= n;
        memcpy(buf + off, argv[i], (size_t)n);
        argv_va[i] = top - (sizeof(buf) - off);
    }
    /* Pointer block below the strings: argc, argv[], NULL, envp[],
     * NULL, auxv pairs, AT_NULL. Count qwords, align to 16. */
    int aux_pairs = 10;
    int qwords = 1 + argc + 1 + envc + 1 + aux_pairs * 2;
    uint64_t block = (uint64_t)qwords * 8;
    uint64_t strings_va = top - (sizeof(buf) - off);
    sp = (strings_va - block) & ~15ULL;
    if (sp < top - USER_STACK_PAGES * PAGE + PAGE)
        return 0;
    uint64_t q[64];
    int qi = 0;
    q[qi++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++)
        q[qi++] = argv_va[i];
    q[qi++] = 0;
    for (int i = 0; i < envc; i++)
        q[qi++] = env_va[i];
    q[qi++] = 0;
    uint64_t phdr_va = (elf && elf->phdr_vaddr) ? bias + elf->phdr_vaddr : 0;
    q[qi++] = AUXV_AT_PHDR;   q[qi++] = phdr_va;
    q[qi++] = AUXV_AT_PHENT;  q[qi++] = 56;
    q[qi++] = AUXV_AT_PHNUM;  q[qi++] = elf ? elf->phnum : 0;
    q[qi++] = AUXV_AT_PAGESZ; q[qi++] = PAGE;
    q[qi++] = AUXV_AT_ENTRY;  q[qi++] = entry;
    q[qi++] = AUXV_AT_UID;    q[qi++] = (uint64_t)uid;
    q[qi++] = AUXV_AT_EUID;   q[qi++] = (uint64_t)uid;
    q[qi++] = AUXV_AT_GID;    q[qi++] = (uint64_t)gid;
    q[qi++] = AUXV_AT_EGID;   q[qi++] = (uint64_t)gid;
    q[qi++] = AUXV_AT_RANDOM; q[qi++] = random_va;
    q[qi++] = AUXV_AT_NULL;   q[qi++] = 0;
    /* aux_pairs recount: 10 pairs written above. */
    if (proc_write_bytes(p, sp, q, (uint64_t)qi * 8) != 0)
        return 0;
    if (proc_write_bytes(p, strings_va, buf + off,
                         sizeof(buf) - off) != 0)
        return 0;
    return sp;
}

/* ---------------- PE32+ loading (Windows personality) ---------- */

#define PE_SCN_MEM_EXECUTE 0x20000000u
#define PE_SCN_MEM_READ    0x40000000u
#define PE_SCN_MEM_WRITE   0x80000000u

static int str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb + 32);
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

/* Map a PE image at base. Headers RO+NX, sections per their
 * characteristics (parser already refused W+X). */
static int map_pe_image(process_t *p, const uint8_t *buf, uint64_t size,
                        const pe32_info_t *info,
                        const pe32_section_t *secs, uint64_t base)
{
    vmm_t v;
    proc_vmm(p, &v);
    if (!tushi_user_range_ok(base, info->image_size))
        return -TUSHI_ENOEXEC;
    int rc = map_user_range(p, &v, base, info->headers_size,
                            VMM_PRESENT | VMM_USER | VMM_NX);
    if (rc != 0)
        return rc;
    uint64_t hdr_copy = info->headers_size < size
                            ? info->headers_size : size;
    if (proc_write_bytes(p, base, buf, hdr_copy) != 0)
        return -TUSHI_ENOEXEC;
    for (uint32_t i = 0; i < info->section_count; i++) {
        const pe32_section_t *s = &secs[i];
        uint64_t span = s->vsize > s->raw_size ? s->vsize : s->raw_size;
        if (span == 0)
            continue;
        uint64_t flags = VMM_USER;
        if (s->chars & (PE_SCN_MEM_READ | PE_SCN_MEM_EXECUTE))
            flags |= VMM_PRESENT;
        if (s->chars & PE_SCN_MEM_WRITE)
            flags |= VMM_WRITE;
        if (!(s->chars & PE_SCN_MEM_EXECUTE))
            flags |= VMM_NX;
        rc = map_user_range(p, &v, base + s->va, span, flags);
        if (rc != 0)
            return rc;
        if (s->raw_size &&
            proc_write_bytes(p, base + s->va, buf + s->raw_ptr,
                             s->raw_size) != 0)
            return -TUSHI_ENOEXEC;
    }
    return 0;
}

struct reloc_ctx {
    process_t *p;
    uint64_t base;
    int64_t delta;
    int err;
    int count;
};
static int reloc_cb(void *ctx_, uint32_t rva, int type)
{
    struct reloc_ctx *c = ctx_;
    if (type == 0)
        return 0; /* ABSOLUTE padding */
    if (++c->count > 262144) { /* DoS cap under exec mutex */
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    if (type != 10) { /* DIR64 only */
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    uint64_t val = 0;
    if (proc_read_bytes(c->p, c->base + rva, &val, 8) != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    val = (uint64_t)((int64_t)val + c->delta);
    if (proc_write_bytes(c->p, c->base + rva, &val, 8) != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    return 0;
}

static int apply_pe_relocs(process_t *p, const uint8_t *buf,
                           uint64_t size, const pe32_info_t *info,
                           const pe32_section_t *secs, uint64_t base)
{
    if (base == info->image_base)
        return 0;
    if (info->reloc_rva == 0) {
        klog(LOG_WARN, "exec", "PE needs reloc but has none");
        return -TUSHI_ENOEXEC;
    }
    struct reloc_ctx c = {p, base,
                          (int64_t)(base - info->image_base), 0, 0};
    int rc = pe32_reloc_foreach(buf, size, info, secs, reloc_cb, &c);
    if (c.err)
        return c.err;
    return rc == 0 ? 0 : -TUSHI_ENOEXEC;
}

/* Scratch image loading: map file bytes into a kernel VA window. */
static int scratch_load(const char *path, uint64_t scratch_va,
                        uint8_t **buf_out, uint64_t *size_out,
                        int *nframes_out)
{
    tushi_stat_t st;
    int rc = vfs_stat_kernel(path, &st);
    if (rc != 0)
        return rc;
    if (st.is_dir)
        return -TUSHI_EISDIR;
    if (st.size == 0 || st.size > EXEC_IMAGE_MAX)
        return -TUSHI_ENOEXEC;
    int n = (int)((st.size + PAGE - 1) / PAGE);
    for (int i = 0; i < n; i++) {
        uint64_t pa = frame_alloc_zero();
        if (!pa) {
            for (int j = 0; j < i; j++) {
                uint64_t old = 0;
                if (kernel_unmap(scratch_va + (uint64_t)j * PAGE,
                                 &old) == 0) {
                    hal_invlpg(scratch_va + (uint64_t)j * PAGE);
                    frame_free(old);
                }
            }
            return -TUSHI_ENOMEM;
        }
        if (kernel_map(scratch_va + (uint64_t)i * PAGE, pa,
                       VMM_PRESENT | VMM_WRITE | VMM_NX) != 0) {
            frame_free(pa);
            for (int j = 0; j < i; j++) {
                uint64_t old = 0;
                if (kernel_unmap(scratch_va + (uint64_t)j * PAGE,
                                 &old) == 0) {
                    hal_invlpg(scratch_va + (uint64_t)j * PAGE);
                    frame_free(old);
                }
            }
            return -TUSHI_ENOMEM;
        }
    }
    int64_t got = vfs_read_file_kernel(path, (void *)(uintptr_t)scratch_va,
                                       st.size);
    if (got != (int64_t)st.size) {
        for (int i = 0; i < n; i++) {
            uint64_t old = 0;
            if (kernel_unmap(scratch_va + (uint64_t)i * PAGE,
                             &old) == 0) {
                hal_invlpg(scratch_va + (uint64_t)i * PAGE);
                frame_free(old);
            }
        }
        return got < 0 ? (int)got : -TUSHI_EIO;
    }
    *buf_out = (uint8_t *)(uintptr_t)scratch_va;
    *size_out = st.size;
    *nframes_out = n;
    return 0;
}

static void scratch_free(uint64_t scratch_va, int nframes)
{
    for (int i = 0; i < nframes; i++) {
        uint64_t old = 0;
        if (kernel_unmap(scratch_va + (uint64_t)i * PAGE, &old) == 0) {
            hal_invlpg(scratch_va + (uint64_t)i * PAGE);
            frame_free(old);
        }
    }
}

struct import_ctx {
    process_t *p;
    uint64_t app_base;
    const uint8_t *dll_buf;
    uint64_t dll_size;
    const pe32_info_t *dll_info;
    const pe32_section_t *dll_secs;
    uint64_t dll_base;
    int err;
    int resolved;
};
static int thunk_cb(void *ctx_, uint32_t iat_rva, const char *name,
                    uint16_t ordinal, int by_ordinal)
{
    struct import_ctx *c = ctx_;
    if (c->resolved > 65536) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    uint32_t func_rva = 0;
    int rc = by_ordinal
        ? pe32_export_lookup_ordinal(c->dll_buf, c->dll_size,
                                     c->dll_info, c->dll_secs,
                                     ordinal, &func_rva)
        : pe32_export_lookup(c->dll_buf, c->dll_size, c->dll_info,
                             c->dll_secs, name, &func_rva);
    if (rc != 0) {
        klog(LOG_WARN, "exec", "unresolved import %s",
             by_ordinal ? "(ordinal)" : name);
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    uint64_t target = c->dll_base + func_rva;
    if (proc_write_bytes(c->p, c->app_base + iat_rva, &target, 8) != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    c->resolved++;
    return 0;
}

struct dll_ctx {
    process_t *p;
    const uint8_t *buf;
    uint64_t size;
    const pe32_info_t *info;
    const pe32_section_t *secs;
    uint64_t app_base;
    int err;
    int dll_loaded;
    uint64_t dll_base;
    /* kernel32 image kept in scratch until imports are done */
    uint8_t *dll_buf;
    uint64_t dll_size;
    pe32_info_t dll_info;
    pe32_section_t dll_secs[PE32_MAX_SECTIONS];
    int dll_nframes;
};
static int import_dll_cb(void *ctx_, const pe32_import_dll_t *dll)
{
    struct dll_ctx *c = ctx_;
    if (!str_ieq(dll->dll_name, "kernel32.dll")) {
        klog(LOG_WARN, "exec", "unsupported DLL %s", dll->dll_name);
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    if (!c->dll_loaded) {
        int rc = scratch_load("/lib/kernel32.dll", EXEC_SCRATCH_DLL,
                              &c->dll_buf, &c->dll_size,
                              &c->dll_nframes);
        if (rc != 0) {
            klog(LOG_WARN, "exec", "kernel32.dll load failed rc=%d",
                 (int64_t)rc);
            c->err = rc;
            return 1;
        }
        if (pe32_parse(c->dll_buf, c->dll_size, &c->dll_info,
                       c->dll_secs) != 0) {
            c->err = -TUSHI_ENOEXEC;
            return 1;
        }
        if (c->dll_info.tls_rva != 0) {
            c->err = -TUSHI_ENOEXEC; /* TLS callbacks not run */
            return 1;
        }
        c->dll_base = c->dll_info.image_base;
        /* Avoid overlapping app, TEB/PEB/heap region and stack. */
        uint64_t lo = c->app_base, hi = lo + c->info->image_size;
        if ((c->dll_base < hi &&
             lo < c->dll_base + c->dll_info.image_size) ||
            (c->dll_base < WIN_HEAP + WIN_HEAP_PAGES * PAGE &&
             WIN_TEB < c->dll_base + c->dll_info.image_size) ||
            (c->dll_base < USER_STACK_TOP &&
             USER_STACK_TOP - USER_STACK_PAGES * PAGE <
                 c->dll_base + c->dll_info.image_size))
            c->dll_base = hi + 0x10000ULL - (hi & 0xffffULL);
        rc = map_pe_image(c->p, c->dll_buf, c->dll_size, &c->dll_info,
                          c->dll_secs, c->dll_base);
        if (rc == 0)
            rc = apply_pe_relocs(c->p, c->dll_buf, c->dll_size,
                                 &c->dll_info, c->dll_secs, c->dll_base);
        if (rc != 0) {
            c->err = rc;
            return 1;
        }
        c->dll_loaded = 1;
        klog(LOG_INFO, "exec", "kernel32.dll mapped at %x",
             c->dll_base);
    }
    struct import_ctx ic = {c->p, c->app_base, c->dll_buf, c->dll_size,
                            &c->dll_info, c->dll_secs, c->dll_base,
                            0, 0};
    int rc = pe32_import_thunk_foreach(c->buf, c->size, c->info,
                                       c->secs, dll, thunk_cb, &ic);
    if (ic.err) {
        c->err = ic.err;
        return 1;
    }
    if (rc != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    klog(LOG_INFO, "exec", "resolved %u kernel32 imports",
         (uint64_t)ic.resolved);
    return 0;
}

/* PEB/TEB/heap construction (public offsets, see kernel32.c). */
static int setup_windows_env(process_t *p, uint64_t image_base,
                             int pid)
{
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t flags = VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX;
    int rc = map_user_page(p, &v, WIN_TEB, flags);
    if (rc == 0)
        rc = map_user_page(p, &v, WIN_PEB, flags);
    if (rc == 0)
        rc = map_user_page(p, &v, WIN_PARAMS, flags);
    if (rc == 0)
        rc = map_user_range(p, &v, WIN_HEAP,
                            WIN_HEAP_PAGES * PAGE, flags);
    if (rc != 0)
        return rc;
    uint8_t teb[0x100];
    memset(teb, 0, sizeof(teb));
    uint64_t stack_base = USER_STACK_TOP;
    uint64_t stack_limit = USER_STACK_TOP - USER_STACK_PAGES * PAGE;
    memcpy(teb + 0x08, &stack_base, 8);   /* NtTib.StackBase */
    memcpy(teb + 0x10, &stack_limit, 8);  /* NtTib.StackLimit */
    uint64_t self = WIN_TEB;
    memcpy(teb + 0x30, &self, 8);         /* NtTib.Self */
    uint64_t upid = (uint64_t)pid;
    memcpy(teb + 0x40, &upid, 8);         /* ClientId.UniqueProcess */
    uint64_t peb = WIN_PEB;
    memcpy(teb + 0x60, &peb, 8);          /* ProcessEnvironmentBlock */
    if (proc_write_bytes(p, WIN_TEB, teb, sizeof(teb)) != 0)
        return -TUSHI_ENOEXEC;
    uint8_t peb_buf[0x100];
    memset(peb_buf, 0, sizeof(peb_buf));
    memcpy(peb_buf + 0x10, &image_base, 8); /* ImageBaseAddress */
    uint64_t params = WIN_PARAMS;
    memcpy(peb_buf + 0x20, &params, 8);     /* ProcessParameters */
    uint64_t heap = WIN_HEAP;
    memcpy(peb_buf + 0x30, &heap, 8);       /* ProcessHeap */
    if (proc_write_bytes(p, WIN_PEB, peb_buf, sizeof(peb_buf)) != 0)
        return -TUSHI_ENOEXEC;
    p->peb = WIN_PEB;
    p->teb = WIN_TEB;
    p->task->gs_base = WIN_TEB;
    return 0;
}

static int load_pe_image(process_t *p, const uint8_t *buf, uint64_t size,
                         uint64_t force_base, uint64_t *entry_out,
                         uint64_t *base_out)
{
    pe32_info_t info;
    pe32_section_t secs[PE32_MAX_SECTIONS];
    if (pe32_parse(buf, size, &info, secs) != 0)
        return -TUSHI_ENOEXEC;
    if (info.tls_rva != 0) {
        klog(LOG_WARN, "exec", "PE TLS directory not supported");
        return -TUSHI_ENOEXEC;
    }
    uint64_t base = force_base ? force_base : info.image_base;
    int rc = map_pe_image(p, buf, size, &info, secs, base);
    if (rc != 0)
        return rc;
    rc = apply_pe_relocs(p, buf, size, &info, secs, base);
    if (rc != 0)
        return rc;
    if (info.import_rva != 0) {
        struct dll_ctx c;
        memset(&c, 0, sizeof(c));
        c.p = p;
        c.buf = buf;
        c.size = size;
        c.info = &info;
        c.secs = secs;
        c.app_base = base;
        int frc = pe32_import_foreach(buf, size, &info, secs,
                                      import_dll_cb, &c);
        if (c.dll_nframes)
            scratch_free(EXEC_SCRATCH_DLL, c.dll_nframes);
        if (c.err)
            return c.err;
        if (frc != 0)
            return -TUSHI_ENOEXEC;
    }
    *entry_out = base + info.entry_rva;
    *base_out = base;
    return 0;
}

/* ---------------- process creation ---------------- */

static process_t *proc_slot_alloc(void)
{
    process_t *p = NULL;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    for (int i = 0; i < TASK_MAX; i++) {
        if (!g_procs[i].task) {
            p = &g_procs[i];
            memset(p, 0, sizeof(*p));
            p->task = (task_t *)(uintptr_t)1; /* reserve */
            break;
        }
    }
    if (flags & (1ULL << 9))
        hal_sti();
    return p;
}

/* Allocate task + PML4 + user stack. On failure the zombie path
 * reaps everything and NULL is returned with *err set. */
static process_t *proc_begin(const char *name, int uid, int gid,
                             uint32_t caps, int parent_pid, int *err)
{
    process_t *p = proc_slot_alloc();
    if (!p) {
        *err = -TUSHI_ENOMEM;
        return NULL;
    }
    task_t *t = task_alloc(name, PRIO_NORMAL);
    if (!t) {
        p->task = NULL;
        *err = -TUSHI_ENOMEM;
        return NULL;
    }
    p->task = t;
    t->is_user = 1;
    t->proc = p;
    t->uid = uid;
    t->gid = gid;
    t->caps = caps;
    t->parent_pid = parent_pid;
    p->mmap_next = MMAP_BASE;

    uint64_t pml4 = frame_alloc_zero();
    if (!pml4 || proc_track(p, pml4) != 0) {
        if (pml4)
            frame_free(pml4);
        goto fail;
    }
    p->pml4_phys = pml4;
    {
        uint64_t *dst = phys_ptr(pml4);
        uint64_t *src = phys_ptr(kernel_pml4_phys());
        for (int i = 256; i < 512; i++)
            dst[i] = src[i];
    }
    vmm_t v;
    proc_vmm(p, &v);
    for (uint32_t i = 0; i < USER_STACK_PAGES; i++) {
        uint64_t va = USER_STACK_TOP - (uint64_t)(i + 1) * PAGE;
        int rc = map_user_page(p, &v, va,
                               VMM_PRESENT | VMM_USER | VMM_WRITE |
                                   VMM_NX);
        if (rc != 0)
            goto fail;
    }
    t->pml4_phys = pml4;
    return p;
fail:
    t->state = TASK_ZOMBIE;
    t->exit_code = -1;
    {
        int code;
        task_wait(t->id, &code);
    }
    *err = -TUSHI_ENOMEM;
    return NULL;
}

static int proc_fail(process_t *p, int err)
{
    task_t *t = p->task;
    t->state = TASK_ZOMBIE;
    t->exit_code = -1;
    int code;
    task_wait(t->id, &code); /* frees frames + stack + slot */
    return err;
}

static int proc_start(process_t *p)
{
    task_start(p->task);
    klog(LOG_INFO, "proc",
         "created %s pid=%u pers=%u uid=%u gid=%u caps=%u entry=%x",
         p->task->name, (uint64_t)p->task->id,
         (uint64_t)p->task->personality, (uint64_t)p->task->uid,
         (uint64_t)p->task->gid, (uint64_t)p->task->caps, p->entry);
    return p->task->id;
}

int process_create(const uint8_t *elf, uint64_t elf_size, uint64_t arg,
                   const char *name)
{
    int err = 0;
    /* Embedded self-test programs run unprivileged (M11). */
    process_t *p = proc_begin(name, 1000, 1000, 0, 0, &err);
    if (!p)
        return err;
    elf64_info_t info;
    uint64_t entry = 0;
    int rc = load_elf_image(p, elf, elf_size, 0, &info, &entry);
    if (rc != 0)
        return proc_fail(p, rc);
    p->entry = entry;
    p->arg = arg;
    p->arg2 = 0;
    p->user_stack_top = USER_STACK_TOP - 8; /* rsp%16==8 legacy */
    p->task->personality = PERSONALITY_NATIVE;
    p->brk_base = p->brk_cur = align_up(info.load_max, PAGE);
    return proc_start(p);
}

static const char *path_basename(const char *path)
{
    const char *base = path;
    for (const char *s = path; *s; s++)
        if (*s == '/')
            base = s + 1;
    return base;
}

void process_exec_warmup(void)
{
    const uint64_t vas[2] = {EXEC_SCRATCH, EXEC_SCRATCH_DLL};
    for (int i = 0; i < 2; i++) {
        uint64_t pa = frame_alloc_zero();
        if (!pa)
            return;
        if (kernel_map(vas[i], pa,
                       VMM_PRESENT | VMM_WRITE | VMM_NX) == 0) {
            uint64_t old = 0;
            if (kernel_unmap(vas[i], &old) == 0) {
                hal_invlpg(vas[i]);
                frame_free(old);
            }
        } else {
            frame_free(pa);
        }
    }
}

int process_spawn(const spawn_opts_t *opts)
{
    if (!opts || !opts->path || opts->argc < 0 || opts->argc > 15)
        return -TUSHI_EINVAL;
    tushi_stat_t st;
    int rc = vfs_stat_kernel(opts->path, &st);
    if (rc != 0)
        return rc;
    if (st.is_dir)
        return -TUSHI_ENOEXEC;
    if (!vfs_exec_allowed(opts->uid, opts->gid, st.perms,
                          st.owner_uid, st.owner_gid))
        return -TUSHI_EACCES;
    rc = vfs_ancestors_ok_kernel(opts->path, opts->uid, opts->gid);
    if (rc != 0)
        return rc;

    mutex_lock(&g_exec_mutex);
    uint8_t *buf = NULL;
    uint64_t size = 0;
    int nframes = 0;
    rc = scratch_load(opts->path, EXEC_SCRATCH, &buf, &size,
                      &nframes);
    if (rc != 0) {
        mutex_unlock(&g_exec_mutex);
        return rc;
    }
    /* TOCTOU: re-check the file actually loaded. */
    {
        tushi_stat_t st2;
        if (vfs_stat_kernel(opts->path, &st2) != 0 ||
            st2.inode != st.inode || st2.size != size ||
            !vfs_exec_allowed(opts->uid, opts->gid, st2.perms,
                              st2.owner_uid, st2.owner_gid)) {
            scratch_free(EXEC_SCRATCH, nframes);
            mutex_unlock(&g_exec_mutex);
            return -TUSHI_EACCES;
        }
    }

    int err = 0;
    process_t *p = proc_begin(path_basename(opts->path), opts->uid,
                              opts->gid, opts->caps,
                              opts->parent_pid, &err);
    if (!p) {
        scratch_free(EXEC_SCRATCH, nframes);
        mutex_unlock(&g_exec_mutex);
        return err;
    }

    int is_elf = size >= 4 && buf[0] == 0x7f && buf[1] == 'E' &&
                 buf[2] == 'L' && buf[3] == 'F';
    int is_pe = size >= 2 && buf[0] == 'M' && buf[1] == 'Z';
    if (is_elf) {
        elf64_info_t info;
        elf64_segment_t segs[ELF64_MAX_SEGMENTS];
        int nseg = 0;
        if (elf64_parse(buf, size, &info, segs, &nseg) != 0) {
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        if (info.has_dynamic && !info.has_tushi_note) {
            klog(LOG_WARN, "exec",
                 "ELF %s needs dynamic relocations, unsupported",
                 opts->path);
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        if (info.has_interp) {
            klog(LOG_WARN, "exec",
                 "dynamic ELF %s interp=%s not supported",
                 opts->path, info.interp);
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        uint64_t bias = (info.type == 3 && info.load_min < PAGE)
                            ? ELF_DYN_BIAS : 0;
        uint64_t entry = 0;
        rc = load_elf_image(p, buf, size, bias, &info, &entry);
        if (rc != 0)
            goto out_fail;
        p->entry = entry;
        p->image_base = bias + info.load_min;
        p->brk_base = p->brk_cur =
            align_up(bias + info.load_max, PAGE);
        p->task->personality = info.has_tushi_note
                                   ? PERSONALITY_NATIVE
                                   : PERSONALITY_LINUX;
        const char *argv_default[1];
        const char *const *argv = opts->argv;
        int argc = opts->argc;
        if (argc == 0) {
            argv_default[0] = opts->path;
            argv = argv_default;
            argc = 1;
        }
        uint64_t rsp = build_user_stack(p, argc, argv, opts->uid,
                                        opts->gid, &info, bias, entry);
        if (!rsp) {
            rc = -TUSHI_ENOMEM;
            goto out_fail;
        }
        p->user_stack_top = rsp;
        p->arg = (uint64_t)argc;
        p->arg2 = rsp + 8; /* argv array */
    } else if (is_pe) {
        uint64_t entry = 0, base = 0;
        rc = load_pe_image(p, buf, size, opts->force_base, &entry,
                           &base);
        if (rc != 0)
            goto out_fail;
        p->entry = entry;
        p->image_base = base;
        p->task->personality = PERSONALITY_WINDOWS;
        rc = setup_windows_env(p, base, p->task->id);
        if (rc != 0)
            goto out_fail;
        /* Fake return address 0 at [rsp], rsp%16==8 like a call. */
        uint64_t zero = 0;
        if (proc_write_bytes(p, USER_STACK_TOP - 8, &zero, 8) != 0) {
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        p->user_stack_top = USER_STACK_TOP - 8;
        p->arg = base;   /* RCX = image base */
        p->arg2 = p->peb; /* RDX = PEB */
    } else {
        rc = -TUSHI_ENOEXEC;
        goto out_fail;
    }

    scratch_free(EXEC_SCRATCH, nframes);
    mutex_unlock(&g_exec_mutex);
    return proc_start(p);

out_fail:
    scratch_free(EXEC_SCRATCH, nframes);
    mutex_unlock(&g_exec_mutex);
    return proc_fail(p, rc);
}

_Noreturn void process_enter_current(void)
{
    task_t *t = task_current();
    process_t *p = t->proc;
    klog(LOG_INFO, "proc", "entering ring3 %s pid=%u pers=%u",
         t->name, (uint64_t)t->id, (uint64_t)t->personality);
    hal_wrmsr(0xC0000100u, t->fs_base);
    hal_wrmsr(0xC0000101u, t->gs_base);
    enter_user(p->entry, p->user_stack_top, p->arg, p->arg2);
}

void display_process_exit(process_t *p); /* display.c (M7) */

void process_reap(task_t *t)
{
    process_t *p = t->proc;
    if (!p)
        return;
    display_process_exit(p); /* release FB claim + shm refs (M7) */
    for (int i = 0; i < p->frame_count; i++)
        if (p->frames[i])
            frame_free(p->frames[i]);
    memset(p, 0, sizeof(*p));
    t->proc = NULL;
}

/* ---------------- mmap / munmap / brk ---------------- */

int64_t process_mmap(uint64_t len, uint64_t prot)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (len == 0 || len > 64ULL * 1024 * 1024)
        return -TUSHI_EINVAL;
    if (prot & ~(uint64_t)(TUSHI_PROT_READ | TUSHI_PROT_WRITE |
                           TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL;
    if ((prot & TUSHI_PROT_WRITE) && (prot & TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL; /* W^X */
    process_t *p = t->proc;
    uint64_t span = align_up(len, PAGE);
    uint64_t va = p->mmap_next;
    if (va + span > MMAP_LIMIT || va + span < va)
        return -TUSHI_ENOMEM;
    uint64_t flags = VMM_USER;
    if (prot != 0)
        flags |= VMM_PRESENT; /* prot=0: reserved, non-present */
    if (prot & TUSHI_PROT_WRITE)
        flags |= VMM_WRITE;
    if (!(prot & TUSHI_PROT_EXEC))
        flags |= VMM_NX;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t mapped = 0;
    int rc = map_user_range_n(p, &v, va, span, flags, &mapped);
    if (rc != 0) {
        /* Roll back only pages mapped by this call. */
        for (uint64_t a = va; a < va + mapped * PAGE; a += PAGE) {
            uint64_t old = 0;
            if (vmm_unmap(&v, a, &old) == 0) {
                hal_invlpg(a);
                proc_untrack_free(p, old);
            }
        }
        return rc;
    }
    p->mmap_next = va + span;
    return (int64_t)va;
}

int process_munmap(uint64_t addr, uint64_t len)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (len == 0 || (addr & (PAGE - 1)) != 0)
        return -TUSHI_EINVAL;
    if (addr < MMAP_BASE || addr >= MMAP_LIMIT ||
        len > MMAP_LIMIT - addr)
        return -TUSHI_EINVAL;
    process_t *p = t->proc;
    /* Refuse to munmap shared-memory / framebuffer ranges: their
     * frames are not owned by this process and freeing them here
     * would corrupt the owner (M7). Use SHM_UNMAP instead. */
    uint64_t end = align_up(addr + len, PAGE);
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va)
            continue;
        uint64_t s0 = p->shm_maps[i].va;
        uint64_t s1 = s0 + p->shm_maps[i].pages * PAGE;
        if (addr < s1 && s0 < end)
            return -TUSHI_EINVAL;
    }
    if (p->fb_va) {
        uint64_t s1 = p->fb_va + p->fb_pages * PAGE;
        if (addr < s1 && p->fb_va < end)
            return -TUSHI_EINVAL;
    }
    vmm_t v;
    proc_vmm(p, &v);
    for (uint64_t a = addr; a < end; a += PAGE) {
        uint64_t old = 0;
        if (vmm_unmap(&v, a, &old) == 0) {
            hal_invlpg(a);
            proc_untrack_free(p, old);
        }
    }
    return 0;
}

/* ---------------- shared frame mapping (M7) ---------------- */

int64_t process_map_frames(const uint64_t *frames, uint64_t pages,
                           uint64_t extra_flags)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (pages == 0 || pages > 8192)
        return -TUSHI_EINVAL;
    process_t *p = t->proc;
    uint64_t va = p->mmap_next;
    uint64_t span = pages * PAGE;
    if (va + span > MMAP_LIMIT || va + span < va)
        return -TUSHI_ENOMEM;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t flags = VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX |
                     extra_flags;
    for (uint64_t i = 0; i < pages; i++) {
        if (vmm_map(&v, va + i * PAGE, frames[i], flags) != 0) {
            for (uint64_t j = 0; j < i; j++) {
                uint64_t old = 0;
                vmm_unmap(&v, va + j * PAGE, &old);
                hal_invlpg(va + j * PAGE);
            }
            return -TUSHI_ENOMEM;
        }
    }
    p->mmap_next = va + span;
    return (int64_t)va;
}

int process_unmap_frames(uint64_t va, uint64_t pages)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    vmm_t v;
    proc_vmm(p, &v);
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t old = 0;
        if (vmm_unmap(&v, va + i * PAGE, &old) == 0)
            hal_invlpg(va + i * PAGE);
    }
    return 0;
}

int64_t process_brk(uint64_t addr)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    if (addr == 0)
        return (int64_t)p->brk_cur;
    if (addr < p->brk_base || addr > p->brk_base + 16ULL * 1024 * 1024)
        return (int64_t)p->brk_cur; /* Linux: failure returns old */
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t old_top = align_up(p->brk_cur, PAGE);
    uint64_t new_top = align_up(addr, PAGE);
    if (new_top > old_top) {
        uint64_t mapped = 0;
        int rc = map_user_range_n(p, &v, old_top, new_top - old_top,
                                  VMM_PRESENT | VMM_USER | VMM_WRITE |
                                      VMM_NX, &mapped);
        if (rc != 0) {
            for (uint64_t a = old_top; a < old_top + mapped * PAGE;
                 a += PAGE) {
                uint64_t old = 0;
                if (vmm_unmap(&v, a, &old) == 0) {
                    hal_invlpg(a);
                    proc_untrack_free(p, old);
                }
            }
            return (int64_t)p->brk_cur;
        }
    } else if (new_top < old_top) {
        for (uint64_t a = new_top; a < old_top; a += PAGE) {
            uint64_t old = 0;
            if (vmm_unmap(&v, a, &old) == 0) {
                hal_invlpg(a);
                proc_untrack_free(p, old);
            }
        }
    }
    p->brk_cur = addr;
    return (int64_t)p->brk_cur;
}

/* ---------------- user pointer validation ---------------- */

static int user_pages_ok(uint64_t addr, uint64_t len, int need_write)
{
    if (!tushi_user_range_ok(addr, len))
        return 0;
    if (len == 0)
        return 1;
    task_t *t = task_current();
    if (!t->is_user)
        return 0;
    vmm_t v;
    proc_vmm(t->proc, &v);
    uint64_t va = addr & ~(PAGE - 1);
    uint64_t end = (addr + len + PAGE - 1) & ~(PAGE - 1);
    for (; va < end; va += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk(&v, va, &pte, NULL) != 0)
            return 0;
        if (!(pte & VMM_USER))
            return 0;
        if (need_write && !(pte & VMM_WRITE))
            return 0;
    }
    return 1;
}

int user_range_writable(uint64_t addr, uint64_t len)
{
    return user_pages_ok(addr, len, 1);
}

int copy_from_user(void *dst, uint64_t user_src, uint64_t len)
{
    if (!user_pages_ok(user_src, len, 0))
        return -TUSHI_EFAULT;
    memcpy(dst, (const void *)(uintptr_t)user_src, (size_t)len);
    return 0;
}

int copy_to_user(uint64_t user_dst, const void *src, uint64_t len)
{
    if (!user_pages_ok(user_dst, len, 1))
        return -TUSHI_EFAULT;
    memcpy((void *)(uintptr_t)user_dst, src, (size_t)len);
    return 0;
}

/* ---------------- user fault termination ---------------- */

int handle_user_exception(regs_t *r)
{
    if ((r->cs & 3) != 3)
        return 0;
    task_t *t = task_current();
    uint64_t cr2 = (r->int_no == 14) ? hal_read_cr2() : 0;
    klog(LOG_WARN, "proc",
         "user fault %s pid=%u vec=%u err=%x rip=%x cr2=%x: terminated",
         t->name, (uint64_t)t->id, r->int_no, r->err_code, r->rip, cr2);
    serial_puts("USER-FAULT pid=");
    {
        char buf[12];
        int i = 0;
        uint64_t v = (uint64_t)t->id;
        if (!v)
            serial_putc('0');
        while (v) {
            buf[i++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (i)
            serial_putc(buf[--i]);
    }
    serial_puts("\n");
    task_exit(100 + (int)r->int_no);
}
