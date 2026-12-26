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
#include "idt.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "vfs.h"
#include "elf64.h"
#include "pe32.h"
#include "tushi/syscall.h"
#include "compat.h"
#include "random.h"

#define PAGE 4096ULL
#define USER_STACK_TOP 0x00007FFFFFFFE000ULL
/* 256 KiB main-thread stack (was 8 pages = 32 KiB): real
 * CPython startup overflowed 32 KiB before printing
 * anything (SWARM2 track C guided fix; fault cr2 just
 * below the stack base in _PyPathConfig_ComputeSysPath0).
 * RLIMIT_STACK reports this size. */
#define USER_STACK_PAGES 64u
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
#define SIG_RESTORER_VA 0x00007FFFE0000000ULL

/* ASLR (track E): per-exec placement entropy, page granular.
 * Stack top: 18 bits (1 GiB window below USER_STACK_TOP).
 * mmap arena start: 28 bits (1 TiB window above MMAP_BASE).
 * PIE main image: window [0x10000000, 0x30000000) minus image
 * and the 16 MiB brk growth window (~17 bits for small
 * images); interp: [0x30000000, 0x50000000) minus image.
 * Draws come from the kernel DRBG; with a weak-jitter seed
 * the placement is still varied per exec but predictable to
 * whoever can model the seed (declared in SECURITY.md).
 * ET_EXEC images and PE preferred bases stay fixed, as on
 * Linux without PIE; brk inherits PIE entropy only. */
#define STACK_ASLR_PAGES (1ULL << 18)
#define MMAP_ASLR_PAGES (1ULL << 28)
#define PIE_MAIN_MIN 0x10000000ULL
#define PIE_INTERP_MIN 0x30000000ULL
#define PIE_INTERP_LIMIT 0x50000000ULL
#define BRK_WINDOW (16ULL * 1024 * 1024)

static uint64_t align_up(uint64_t v, uint64_t a);

static uint64_t aslr_stack_top(void)
{
    return USER_STACK_TOP - random_below(STACK_ASLR_PAGES) * PAGE;
}
static uint64_t aslr_mmap_next(void)
{
    return MMAP_BASE + random_below(MMAP_ASLR_PAGES) * PAGE;
}
/* Random page-aligned bias in [min, limit) such that the
 * whole image (load_max from vaddr 0) plus `extra` bytes
 * after it still fit below limit: placement can therefore
 * never collide with the next window or fail the exec. */
static uint64_t aslr_pie_bias(uint64_t load_max, uint64_t extra,
                              uint64_t min, uint64_t limit)
{
    uint64_t need = align_up(load_max, PAGE) + extra;
    if (need >= limit - min)
        return min; /* oversized image: fixed base, the
                     * existing overlap checks decide */
    uint64_t slots = (limit - min - need) / PAGE;
    return min + random_below(slots) * PAGE;
}

_Noreturn void enter_user(uint64_t rip, uint64_t rsp, uint64_t arg,
                          uint64_t arg2);
_Noreturn void enter_user_frame(const user_frame_t *f);
void display_process_exit(process_t *p); /* display.c (M7) */

static process_t g_procs[TASK_MAX];
static mutex_t g_exec_mutex; /* serializes scratch + loaders */
/* M16 shared-file page cache (defined with mmap below). */
static int shared_overlaps(process_t *p, uint64_t addr, uint64_t end);
static void shared_drop_all(process_t *p);
static int process_munmap_shared(process_t *p, int slot);
static int shared_fork_inherit(process_t *child, process_t *parent);

/* Exec gate (review H3), atomic under cli on this single CPU:
 * fork/clone/win-thread creation registers in gate_users for
 * its whole duration and refuses EAGAIN while an exec is in
 * flight; execve refuses EAGAIN (before touching anything)
 * while a creation is in flight. Neither side can therefore
 * create/copy a thread into an image being replaced, and the
 * de-exec scan cannot miss a thread created during the load. */
static int proc_gate_enter(process_t *p)
{
    uint64_t fl = hal_read_rflags();
    hal_cli();
    int rc = p->exec_busy ? -TUSHI_EAGAIN : 0;
    if (rc == 0)
        p->gate_users++;
    if (fl & (1ULL << 9))
        hal_sti();
    return rc;
}
static void proc_gate_leave(process_t *p)
{
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (p->gate_users > 0)
        p->gate_users--;
    if (fl & (1ULL << 9))
        hal_sti();
}

static int proc_track(process_t *p, uint64_t pa)
{
    /* Reuse freed slots (SWARM2 track C guided fix): the
     * count only grew before, so a long-lived process with
     * mmap/munmap churn (CPython startup: pymalloc arenas +
     * musl malloc) exhausted the 8192 tracking slots and
     * got ENOMEM with most frames actually free. The cap
     * is on live frames, as documented in process.h. */
    for (int i = 0; i < p->frame_count; i++) {
        if (!p->frames[i]) {
            p->frames[i] = pa;
            return 0;
        }
    }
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
#define AUXV_AT_BASE 7
#define AUXV_AT_EXECFN 31
#define AUXV_AT_FLAGS 8
#define AUXV_AT_HWCAP 16
#define AUXV_AT_CLKTCK 17
#define AUXV_AT_SECURE 23

/* AT_HWCAP: CPUID leaf 1 EDX, exactly what the CPU reports
 * (musl uses it for ifunc variant selection; no invented bits). */
static uint64_t auxv_hwcap(void)
{
    uint32_t eax, ebx, ecx, edx;
    hal_cpuid(1, 0, &eax, &ebx, &ecx, &edx);
    (void)eax; (void)ebx; (void)ecx;
    return edx;
}

static const char *const g_env[] = {
    "PATH=/bin", "TERM=serial", "HOME=/home", "USER=tushi", NULL
};

/* Build argc/argv/envp/auxv on the user stack. Returns initial
 * RSP (16-aligned, argc at [rsp]) or 0 on error. */
static uint64_t build_user_stack(process_t *p, int argc,
                                 const char *const *argv, int envc,
                                 const char *const *envp, int uid,
                                 int gid,
                                 const elf64_info_t *elf, uint64_t bias,
                                 uint64_t entry, uint64_t interp_base,
                                 const char *execfn)
{
    /* Static, but only ever called from load_program_image
     * under g_exec_mutex (review H1 audit). */
    static uint8_t buf[8192];
    uint64_t top = p->stack_top ? p->stack_top : USER_STACK_TOP;
    uint64_t sp = top;
    /* Strings first, growing down from the top. We stage the whole
     * block in buf[] indexed from its end. */
    uint64_t off = sizeof(buf);
    uint64_t argv_va[32];
    uint64_t env_va[32];
    if (argc < 0 || argc > 32 || envc < 0 || envc > 32)
        return 0;
    if (!envp) { /* spawn default environment */
        envp = g_env;
        envc = 0;
        while (g_env[envc])
            envc++;
    }
    /* AT_RANDOM bytes: DRBG output (stack canary / hash
     * seed material; strength = declared source class). */
    off -= 16;
    random_fill(buf + off, 16);
    uint64_t random_va = top - (sizeof(buf) - off);
    for (int i = envc - 1; i >= 0; i--) {
        uint64_t n = kstrlen(envp[i]) + 1;
        if (n > off)
            return 0;
        off -= n;
        memcpy(buf + off, envp[i], (size_t)n);
        env_va[i] = top - (sizeof(buf) - off);
    }
    uint64_t execfn_va = 0;
    if (execfn) {
        uint64_t n = kstrlen(execfn) + 1;
        if (n > off)
            return 0;
        off -= n;
        memcpy(buf + off, execfn, (size_t)n);
        execfn_va = top - (sizeof(buf) - off);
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
    int aux_pairs = 17; /* incl. AT_NULL */
    int qwords = 1 + argc + 1 + envc + 1 + aux_pairs * 2;
    uint64_t block = (uint64_t)qwords * 8;
    uint64_t strings_va = top - (sizeof(buf) - off);
    sp = (strings_va - block) & ~15ULL;
    if (sp < top - USER_STACK_PAGES * PAGE + PAGE)
        return 0;
    uint64_t q[128];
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
    q[qi++] = AUXV_AT_BASE;   q[qi++] = interp_base;
    q[qi++] = AUXV_AT_EXECFN; q[qi++] = execfn_va;
    q[qi++] = AUXV_AT_FLAGS;  q[qi++] = 0;
    q[qi++] = AUXV_AT_HWCAP;  q[qi++] = auxv_hwcap();
    q[qi++] = AUXV_AT_CLKTCK; q[qi++] = 100; /* PIT 100 Hz */
    /* AT_SECURE=0 always: no setuid bit exists in TushiFS and
     * exec clears caps, so uid==euid and nothing is privileged
     * about this exec (declared in LINUX_RUNTIME.md). */
    q[qi++] = AUXV_AT_SECURE; q[qi++] = 0;
    q[qi++] = AUXV_AT_NULL;   q[qi++] = 0;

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

/* ---- Windows module registry + DLL loader (M11 fase 5) ----
 * Any DLL in /lib/<basename> can be statically imported or
 * LoadLibrary'd at runtime; imports resolve recursively.
 * DllMain and TLS callbacks run in ring 3 through a generated
 * stub (static imports) or from kernel32's LoadLibrary wrapper
 * (runtime). Refcounts gate unmapping; statically imported
 * modules are never unmapped (declared). */

#define WIN_STUB_VA (WIN_REGION + 0x40000ULL)
#define WIN_TLS_BLOCK_BASE (WIN_REGION + 0x100000ULL)
#define TEB_TLS_SLOTS_OFF 0x1480ULL
#define TEB_TLS_BITMAP_OFF 0x1680ULL

static win_module_t *win_module_find(process_t *p, const char *name)
{
    for (int i = 0; i < PROCESS_MAX_WIN_MODULES; i++)
        if (p->win_modules[i].base &&
            str_ieq(p->win_modules[i].name, name))
            return &p->win_modules[i];
    return NULL;
}

static win_module_t *win_module_by_base(process_t *p, uint64_t base)
{
    for (int i = 0; i < PROCESS_MAX_WIN_MODULES; i++)
        if (p->win_modules[i].base == base && base != 0)
            return &p->win_modules[i];
    return NULL;
}

static int win_range_free(process_t *p, uint64_t base, uint64_t size)
{
    uint64_t end = base + size;
    if (end < base || !tushi_user_range_ok(base, size))
        return 0;
    /* Fixed regions: TEB/PEB/heap/stub/TLS blocks, stack, mmap
     * bump arena and the signal restorer page. */
    uint64_t stop = p->stack_top ? p->stack_top : USER_STACK_TOP;
    const uint64_t fixed[][2] = {
        {WIN_REGION, WIN_TLS_BLOCK_BASE + 0x100000ULL},
        {stop - USER_STACK_PAGES * PAGE, stop},
        {MMAP_BASE, MMAP_LIMIT},
        {SIG_RESTORER_VA, SIG_RESTORER_VA + PAGE},
    };
    for (unsigned i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
        if (base < fixed[i][1] && fixed[i][0] < end)
            return 0;
    for (int i = 0; i < PROCESS_MAX_WIN_MODULES; i++) {
        win_module_t *m = &p->win_modules[i];
        if (!m->base)
            continue;
        if (base < m->base + m->size && m->base < end)
            return 0;
    }
    return 1;
}

static uint64_t win_alloc_base(process_t *p, uint64_t preferred,
                               uint64_t size)
{
    size = align_up(size, PAGE);
    if (preferred && win_range_free(p, preferred, size))
        return preferred;
    for (int i = 0; i < 32; i++) {
        uint64_t base = 0x1C0000000ULL + (uint64_t)i * 0x1000000ULL;
        if (win_range_free(p, base, size))
            return base;
    }
    return 0;
}

static win_module_t *win_module_register(process_t *p, const char *name,
                                         uint64_t base, uint64_t size,
                                         uint64_t entry)
{
    for (int i = 0; i < PROCESS_MAX_WIN_MODULES; i++) {
        win_module_t *m = &p->win_modules[i];
        if (m->base)
            continue;
        memset(m, 0, sizeof(*m));
        int j = 0;
        while (name[j] && j < 31) {
            char c = name[j];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c + 32);
            m->name[j++] = c;
        }
        m->name[j] = '\0';
        m->base = base;
        m->size = align_up(size, PAGE);
        m->entry = entry;
        m->refcount = 1;
        m->tls_index = -1;
        return m;
    }
    return NULL;
}

static void win_unmap_range(process_t *p, uint64_t base, uint64_t size)
{
    vmm_t v;
    proc_vmm(p, &v);
    for (uint64_t a = base; a < base + size; a += PAGE) {
        uint64_t old = 0;
        if (vmm_unmap(&v, a, &old) == 0) {
            hal_invlpg(a);
            proc_untrack_free(p, old);
        }
    }
}

/* Read a bounded C string from a mapped module. 0 ok. */
static int win_read_cstr(process_t *p, uint64_t va, char *out, int cap)
{
    for (int i = 0; i < cap - 1; i++) {
        char c;
        if (proc_read_bytes(p, va + (uint64_t)i, &c, 1) != 0)
            return -1;
        out[i] = c;
        if (c == '\0')
            return 0;
    }
    return -1;
}

/* Export lookup in a mapped module (static imports after load,
 * GetProcAddress at runtime). name==NULL means by ordinal. */
static int win_export_lookup_mapped(process_t *p, win_module_t *m,
                                    const char *name, uint32_t ordinal,
                                    uint64_t *va_out)
{
    uint32_t lfanew = 0;
    if (proc_read_bytes(p, m->base + 0x3c, &lfanew, 4) != 0 ||
        lfanew > m->size - 256)
        return -TUSHI_ENOEXEC;
    uint64_t opt = m->base + lfanew + 24;
    uint16_t magic = 0;
    if (proc_read_bytes(p, opt, &magic, 2) != 0 || magic != 0x20b)
        return -TUSHI_ENOEXEC;
    uint32_t dir[2];
    if (proc_read_bytes(p, opt + 112, dir, 8) != 0 || dir[0] == 0 ||
        dir[0] + 40 > m->size)
        return -TUSHI_ENOENT;
    uint32_t exp[10];
    if (proc_read_bytes(p, m->base + dir[0], exp, sizeof(exp)) != 0)
        return -TUSHI_ENOEXEC;
    uint32_t ord_base = exp[4], nfunc = exp[5], nname = exp[6];
    uint32_t addr_funcs = exp[7], addr_names = exp[8],
             addr_ords = exp[9];
    if (nfunc > 65536 || nname > 65536 ||
        addr_funcs + nfunc * 4 > m->size ||
        addr_names + nname * 4 > m->size ||
        addr_ords + nname * 2 > m->size)
        return -TUSHI_ENOEXEC;
    uint32_t index;
    if (name) {
        int found = 0;
        index = 0;
        for (uint32_t i = 0; i < nname; i++) {
            uint32_t name_rva = 0;
            uint16_t ord = 0;
            if (proc_read_bytes(p, m->base + addr_names + i * 4,
                                &name_rva, 4) != 0 ||
                name_rva >= m->size)
                return -TUSHI_ENOEXEC;
            char buf[128];
            if (win_read_cstr(p, m->base + name_rva, buf,
                              sizeof(buf)) != 0)
                return -TUSHI_ENOEXEC;
            if (kstrcmp(buf, name) == 0) {
                if (proc_read_bytes(p, m->base + addr_ords + i * 2,
                                    &ord, 2) != 0)
                    return -TUSHI_ENOEXEC;
                index = ord;
                found = 1;
                break;
            }
        }
        if (!found)
            return -TUSHI_ENOENT;
    } else {
        if (ordinal < ord_base || ordinal - ord_base >= nfunc)
            return -TUSHI_ENOENT;
        index = ordinal - ord_base;
    }
    if (index >= nfunc)
        return -TUSHI_ENOEXEC;
    uint32_t func_rva = 0;
    if (proc_read_bytes(p, m->base + addr_funcs + index * 4,
                        &func_rva, 4) != 0 || func_rva == 0 ||
        func_rva >= m->size)
        return -TUSHI_ENOEXEC;
    /* Forwarder: RVA points back into the export directory. */
    if (func_rva >= dir[0] && func_rva < dir[0] + dir[1])
        return -TUSHI_ENOSYS;
    *va_out = m->base + func_rva;
    return 0;
}

/* Implicit TLS directory setup for one module: allocate an
 * index, copy the template into a per-thread block, publish it
 * in the TEB slot array and write the index variable. */
static int win_setup_tls(process_t *p, win_module_t *m,
                         const uint8_t *buf, uint64_t size,
                         const pe32_info_t *info,
                         const pe32_section_t *secs, uint64_t base,
                         uint64_t teb_va)
{
    if (info->tls_rva == 0)
        return 0;
    uint32_t off = 0;
    if (pe32_rva_to_offset(info, secs, info->tls_rva, 40, &off) != 0)
        return -TUSHI_ENOEXEC;
    uint64_t dir[5];
    memcpy(dir, buf + off, sizeof(dir));
    (void)size;
    uint64_t start = dir[0], end = dir[1], index_addr = dir[2];
    uint64_t callbacks = dir[3];
    uint32_t zero_fill = (uint32_t)dir[4];
    if (end < start || end - start > 65536 || zero_fill > 65536)
        return -TUSHI_ENOEXEC;
    /* Directory VAs are preferred-base based: rebase them. */
    int64_t delta = (int64_t)(base - info->image_base);
    start = (uint64_t)((int64_t)start + delta);
    end = (uint64_t)((int64_t)end + delta);
    index_addr = (uint64_t)((int64_t)index_addr + delta);
    callbacks = callbacks ? (uint64_t)((int64_t)callbacks + delta) : 0;
    if (start < base || end > base + m->size ||
        index_addr < base || index_addr + 4 > base + m->size)
        return -TUSHI_ENOEXEC;
    if (callbacks && (callbacks < base || callbacks >= base + m->size))
        return -TUSHI_ENOEXEC;
    int index = p->win_tls_next;
    if (index >= 64)
        return -TUSHI_ENOMEM;
    p->win_tls_next++;
    uint64_t block_va = WIN_TLS_BLOCK_BASE + (uint64_t)index * 0x10000ULL;
    uint64_t block_size = align_up((end - start) + zero_fill, PAGE);
    if (block_size == 0)
        block_size = PAGE;
    vmm_t v;
    proc_vmm(p, &v);
    int rc = map_user_range(p, &v, block_va, block_size,
                            VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX);
    if (rc != 0)
        return rc;
    if (end > start) {
        /* Static, but PE load runs under g_exec_mutex. */
        static uint8_t tmp[4096];
        uint64_t done = 0;
        while (done < end - start) {
            uint64_t chunk = end - start - done;
            if (chunk > sizeof(tmp))
                chunk = sizeof(tmp);
            if (proc_read_bytes(p, start + done, tmp, chunk) != 0 ||
                proc_write_bytes(p, block_va + done, tmp, chunk) != 0)
                return -TUSHI_ENOEXEC;
            done += chunk;
        }
    }
    uint32_t idx32 = (uint32_t)index;
    if (proc_write_bytes(p, index_addr, &idx32, 4) != 0)
        return -TUSHI_ENOEXEC;
    if (teb_va) {
        proc_write_bytes(p, teb_va + TEB_TLS_SLOTS_OFF +
                                (uint64_t)index * 8,
                         &block_va, 8);
        uint64_t bitmap = 0;
        proc_read_bytes(p, teb_va + TEB_TLS_BITMAP_OFF, &bitmap, 8);
        bitmap |= 1ULL << index;
        proc_write_bytes(p, teb_va + TEB_TLS_BITMAP_OFF, &bitmap, 8);
    }
    m->tls_index = index;
    m->tls_callbacks = callbacks;
    m->tls_template_va = start;
    m->tls_template_size = end - start;
    m->tls_zero_fill = zero_fill;
    klog(LOG_INFO, "exec", "TLS %s index=%u template=%u callbacks=%x",
         m->name, (uint64_t)index, end - start, callbacks);
    return 0;
}

struct import_resolve_ctx {
    process_t *p;
    const uint8_t *buf;
    uint64_t size;
    const pe32_info_t *info;
    const pe32_section_t *secs;
    uint64_t base;
    int depth;
    int err;
};

static int win_load_dll(process_t *p, const char *name, int static_import,
                        int depth, uint64_t teb_va,
                        win_module_t **out, int *newly_out);

struct thunk_resolve_ctx {
    process_t *p;
    uint64_t importer_base;
    win_module_t *dll;
    int err;
    int resolved;
};
static int thunk_resolve_cb(void *ctx_, uint32_t iat_rva,
                            const char *name, uint16_t ordinal,
                            int by_ordinal)
{
    struct thunk_resolve_ctx *c = ctx_;
    uint64_t target = 0;
    int rc = win_export_lookup_mapped(c->p, c->dll,
                                      by_ordinal ? NULL : name,
                                      ordinal, &target);
    if (rc != 0) {
        klog(LOG_WARN, "exec", "unresolved import %s from %s",
             by_ordinal ? "(ordinal)" : name, c->dll->name);
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    if (proc_write_bytes(c->p, c->importer_base + iat_rva, &target,
                         8) != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    c->resolved++;
    return 0;
}

static int import_dll_cb(void *ctx_, const pe32_import_dll_t *dll)
{
    struct import_resolve_ctx *c = ctx_;
    /* Only a bare basename is accepted: /lib/<name> is the one
     * DLL search path (declared). */
    const char *name = dll->dll_name;
    for (const char *s = name; *s; s++)
        if (*s == '/' || *s == '\\' || *s == ':') {
            klog(LOG_WARN, "exec", "DLL path refused %s", name);
            c->err = -TUSHI_ENOEXEC;
            return 1;
        }
    win_module_t *mod = NULL;
    int newly = 0;
    int rc = win_load_dll(c->p, name, 1, c->depth + 1, c->p->teb,
                          &mod, &newly);
    if (rc != 0) {
        /* A statically imported DLL that cannot load makes the
         * image non-executable (runtime LoadLibrary keeps the
         * precise ENOENT for ERROR_MOD_NOT_FOUND). */
        c->err = rc == -TUSHI_ENOENT ? -TUSHI_ENOEXEC : rc;
        return 1;
    }
    struct thunk_resolve_ctx tc = {c->p, c->base, mod, 0, 0};
    rc = pe32_import_thunk_foreach(c->buf, c->size, c->info, c->secs,
                                   dll, thunk_resolve_cb, &tc);
    if (tc.err) {
        c->err = tc.err;
        return 1;
    }
    if (rc != 0) {
        c->err = -TUSHI_ENOEXEC;
        return 1;
    }
    klog(LOG_INFO, "exec", "resolved %u imports from %s",
         (uint64_t)tc.resolved, mod->name);
    return 0;
}

static int win_resolve_imports(process_t *p, const uint8_t *buf,
                               uint64_t size, const pe32_info_t *info,
                               const pe32_section_t *secs, uint64_t base,
                               int depth)
{
    if (info->import_rva == 0)
        return 0;
    struct import_resolve_ctx c = {p, buf, size, info, secs, base,
                                   depth, 0};
    int rc = pe32_import_foreach(buf, size, info, secs,
                                 import_dll_cb, &c);
    if (c.err)
        return c.err;
    return rc == 0 ? 0 : -TUSHI_ENOEXEC;
}

/* Load (or refcount) one DLL from /lib. Caller holds the exec
 * mutex. depth bounds recursive imports and picks the scratch
 * window so a nested load cannot clobber the importer's image. */
static int win_load_dll(process_t *p, const char *name, int static_import,
                        int depth, uint64_t teb_va,
                        win_module_t **out, int *newly_out)
{
    if (depth > 4)
        return -TUSHI_ENOEXEC;
    win_module_t *existing = win_module_find(p, name);
    if (existing) {
        existing->refcount++;
        if (static_import)
            existing->static_import = 1;
        *out = existing;
        *newly_out = 0;
        return 0;
    }
    char path[64] = "/lib/";
    int j = 5;
    for (int i = 0; name[i] && j < 63; i++) {
        char ch = name[i];
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch + 32);
        path[j++] = ch;
    }
    path[j] = '\0';
    uint64_t scratch = EXEC_SCRATCH_DLL + (uint64_t)depth * 0x800000ULL;
    uint8_t *buf = NULL;
    uint64_t size = 0;
    int nframes = 0;
    int rc = scratch_load(path, scratch, &buf, &size, &nframes);
    if (rc != 0) {
        klog(LOG_WARN, "exec", "DLL %s load failed rc=%d", path,
             (int64_t)rc);
        return rc == -TUSHI_ENOENT ? -TUSHI_ENOENT : rc;
    }
    pe32_info_t info;
    pe32_section_t secs[PE32_MAX_SECTIONS];
    win_module_t *mod = NULL;
    uint64_t base = 0;
    if (pe32_parse(buf, size, &info, secs) != 0) {
        rc = -TUSHI_ENOEXEC;
        goto out;
    }
    base = win_alloc_base(p, info.image_base, info.image_size);
    if (!base) {
        rc = -TUSHI_ENOMEM;
        goto out;
    }
    rc = map_pe_image(p, buf, size, &info, secs, base);
    if (rc == 0)
        rc = apply_pe_relocs(p, buf, size, &info, secs, base);
    if (rc != 0)
        goto out;
    mod = win_module_register(p, name, base, info.image_size,
                              info.entry_rva ? base + info.entry_rva : 0);
    if (!mod) {
        rc = -TUSHI_ENOMEM;
        goto out;
    }
    mod->static_import = static_import;
    rc = win_setup_tls(p, mod, buf, size, &info, secs, base, teb_va);
    if (rc == 0)
        rc = win_resolve_imports(p, buf, size, &info, secs, base, depth);
    if (rc != 0) {
        win_unmap_range(p, base, mod->size);
        memset(mod, 0, sizeof(*mod));
        goto out;
    }
    klog(LOG_INFO, "exec", "DLL %s mapped at %x entry=%x", mod->name,
         base, mod->entry);
    *out = mod;
    *newly_out = 1;
    rc = 0;
out:
    scratch_free(scratch, nframes);
    return rc;
}

/* PEB/TEB/heap construction (public offsets, see kernel32.c).
 * TEB is two pages so the inline TLS slot array at +0x1480 and
 * the allocation bitmap at +0x1680 are real memory. */
static int setup_windows_env(process_t *p, uint64_t image_base,
                             int pid)
{
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t flags = VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX;
    int rc = map_user_range(p, &v, WIN_TEB, 2 * PAGE, flags);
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
    uint64_t stack_base = p->stack_top ? p->stack_top
                                       : USER_STACK_TOP;
    uint64_t stack_limit = stack_base - USER_STACK_PAGES * PAGE;
    memcpy(teb + 0x08, &stack_base, 8);   /* NtTib.StackBase */
    memcpy(teb + 0x10, &stack_limit, 8);  /* NtTib.StackLimit */
    uint64_t self = WIN_TEB;
    memcpy(teb + 0x30, &self, 8);         /* NtTib.Self */
    uint64_t slots = WIN_TEB + TEB_TLS_SLOTS_OFF;
    memcpy(teb + 0x58, &slots, 8);        /* ThreadLocalStoragePointer */
    uint64_t upid = (uint64_t)pid;
    memcpy(teb + 0x40, &upid, 8);         /* ClientId.UniqueProcess */
    memcpy(teb + 0x48, &upid, 8);         /* ClientId.UniqueThread */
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
    p->win_tls_slots_va = slots;
    p->task->gs_base = WIN_TEB;
    return 0;
}

/* Generated entry stub: call TLS callbacks + DllMain for every
 * statically loaded DLL (dependency order = reverse registry
 * order), then the exe's TLS callbacks, then jump to the exe
 * entry with RCX/RDX preserved. A DllMain returning FALSE
 * exits the process with code 225 before the app runs. */
static int win_build_entry_stub(process_t *p, uint64_t app_entry,
                                uint64_t *entry_out)
{
    /* Collect calls: (fn, base) pairs. TLS callbacks are an
     * array in the image; the stub walks it at runtime, so one
     * call site per module handles any count. */
    struct { uint64_t fn; uint64_t base; int is_callbacks; } calls[32];
    int ncalls = 0;
    for (int i = PROCESS_MAX_WIN_MODULES - 1; i >= 0; i--) {
        win_module_t *m = &p->win_modules[i];
        if (!m->base || m->base == p->image_base)
            continue;
        if (m->tls_callbacks && ncalls < 32) {
            calls[ncalls].fn = m->tls_callbacks;
            calls[ncalls].base = m->base;
            calls[ncalls].is_callbacks = 1;
            ncalls++;
        }
        if (m->entry && ncalls < 32) {
            calls[ncalls].fn = m->entry;
            calls[ncalls].base = m->base;
            calls[ncalls].is_callbacks = 0;
            ncalls++;
        }
    }
    win_module_t *exe = win_module_by_base(p, p->image_base);
    if (exe && exe->tls_callbacks && ncalls < 32) {
        calls[ncalls].fn = exe->tls_callbacks;
        calls[ncalls].base = exe->base;
        calls[ncalls].is_callbacks = 1;
        ncalls++;
    }
    if (ncalls == 0) {
        *entry_out = app_entry;
        return 0;
    }
    vmm_t v;
    proc_vmm(p, &v);
    int rc = map_user_page(p, &v, WIN_STUB_VA, VMM_PRESENT | VMM_USER);
    if (rc != 0)
        return rc;
    p->win_stub_va = WIN_STUB_VA;
    uint8_t code[4096];
    int n = 0;
#define EMIT(...) do { \
        const uint8_t b[] = {__VA_ARGS__}; \
        for (unsigned k = 0; k < sizeof(b); k++) code[n++] = b[k]; \
    } while (0)
#define EMIT64(val) do { \
        uint64_t vv = (val); \
        for (int k = 0; k < 8; k++) code[n++] = (uint8_t)(vv >> (8 * k)); \
    } while (0)
    EMIT(0x51);             /* push rcx */
    EMIT(0x52);             /* push rdx */
    EMIT(0x48, 0x83, 0xec, 40); /* sub rsp,40 (shadow+align) */
    for (int i = 0; i < ncalls; i++) {
        if (calls[i].is_callbacks) {
            /* rbx = callback array; loop while *rbx != 0 */
            EMIT(0x48, 0xbb); EMIT64(calls[i].fn); /* mov rbx,imm64 */
            int loop = n;
            EMIT(0x48, 0x8b, 0x03);       /* mov rax,[rbx] */
            EMIT(0x48, 0x85, 0xc0);       /* test rax,rax */
            EMIT(0x74, 0x00);             /* jz done (patched) */
            int jz_at = n - 1;
            EMIT(0x48, 0xb9); EMIT64(calls[i].base); /* mov rcx,base */
            EMIT(0xba, 1, 0, 0, 0);       /* mov edx,1 (ATTACH) */
            EMIT(0x4d, 0x31, 0xc0);       /* xor r8,r8 */
            EMIT(0xff, 0xd0);             /* call rax */
            EMIT(0x48, 0x83, 0xc3, 8);    /* add rbx,8 */
            EMIT(0xeb, 0x00);             /* jmp loop (patched) */
            code[n - 1] = (uint8_t)(loop - n);
            code[jz_at] = (uint8_t)(n - (jz_at + 1));
        } else {
            EMIT(0x48, 0xb9); EMIT64(calls[i].base); /* mov rcx,base */
            EMIT(0xba, 1, 0, 0, 0);       /* mov edx,1 */
            EMIT(0x4d, 0x31, 0xc0);       /* xor r8,r8 */
            EMIT(0x48, 0xb8); EMIT64(calls[i].fn);   /* mov rax,fn */
            EMIT(0xff, 0xd0);             /* call rax */
            EMIT(0x85, 0xc0);             /* test eax,eax */
            EMIT(0x75, 0x0f);             /* jnz ok (+15) */
            EMIT(0xbf, 225, 0, 0, 0);     /* mov edi,225 */
            EMIT(0x48, 0xc7, 0xc0, 1, 0, 0, 0); /* mov rax,1 (EXIT) */
            EMIT(0x0f, 0x05);             /* syscall */
            EMIT(0xcc);                   /* int3 */
        }
    }
    EMIT(0x48, 0x83, 0xc4, 40); /* add rsp,40 */
    EMIT(0x5a);             /* pop rdx */
    EMIT(0x59);             /* pop rcx */
    EMIT(0x48, 0xb8); EMIT64(app_entry); /* mov rax,entry */
    EMIT(0xff, 0xe0);       /* jmp rax */
#undef EMIT
#undef EMIT64
    if (proc_write_bytes(p, WIN_STUB_VA, code, (uint64_t)n) != 0)
        return -TUSHI_ENOEXEC;
    *entry_out = WIN_STUB_VA;
    return 0;
}

static int load_pe_image(process_t *p, const uint8_t *buf, uint64_t size,
                         uint64_t force_base, const char *exe_name,
                         uint64_t *entry_out, uint64_t *base_out)
{
    pe32_info_t info;
    pe32_section_t secs[PE32_MAX_SECTIONS];
    if (pe32_parse(buf, size, &info, secs) != 0)
        return -TUSHI_ENOEXEC;
    uint64_t base = force_base ? force_base : info.image_base;
    int rc = map_pe_image(p, buf, size, &info, secs, base);
    if (rc != 0)
        return rc;
    rc = apply_pe_relocs(p, buf, size, &info, secs, base);
    if (rc != 0)
        return rc;
    p->image_base = base;
    win_module_t *exe = win_module_register(p, exe_name, base,
                                            info.image_size, 0);
    if (!exe)
        return -TUSHI_ENOMEM;
    exe->static_import = 1;
    rc = setup_windows_env(p, base, p->task->id);
    if (rc != 0)
        return rc;
    rc = win_setup_tls(p, exe, buf, size, &info, secs, base, p->teb);
    if (rc != 0)
        return rc;
    rc = win_resolve_imports(p, buf, size, &info, secs, base, 0);
    if (rc != 0)
        return rc;
    uint64_t entry = base + info.entry_rva;
    rc = win_build_entry_stub(p, entry, &entry);
    if (rc != 0)
        return rc;
    *entry_out = entry;
    *base_out = base;
    return 0;
}

/* ---- Windows runtime services for kernel32 (M11 fase 5) ---- */

static int win_copy_name(uint64_t user_name, char *out, int cap)
{
    int i = 0;
    for (; i < cap - 1; i++) {
        char c;
        if (copy_from_user(&c, user_name + (uint64_t)i, 1) != 0)
            return -TUSHI_EFAULT;
        if (c == '\0')
            break;
        if (c == '/' || c == '\\' || c == ':')
            return -TUSHI_EINVAL;
        out[i] = c;
    }
    if (i == 0 || i == cap - 1)
        return -TUSHI_EINVAL;
    out[i] = '\0';
    /* Append .dll when no extension, like LoadLibrary. */
    int has_dot = 0;
    for (int k = 0; out[k]; k++)
        if (out[k] == '.')
            has_dot = 1;
    if (!has_dot) {
        const char *ext = ".dll";
        for (int k = 0; ext[k] && i < cap - 1; k++)
            out[i++] = ext[k];
        out[i] = '\0';
    }
    return 0;
}

static int win_fill_info(win_module_t *m, int newly, uint64_t user_out)
{
    tushi_win_module_info_t info;
    memset(&info, 0, sizeof(info));
    info.base = m->base;
    info.entry = m->entry;
    info.tls_callbacks = m->tls_callbacks;
    info.newly_loaded = (uint32_t)newly;
    info.refcount = (uint32_t)m->refcount;
    if (user_out &&
        copy_to_user(user_out, &info, sizeof(info)) != 0)
        return -TUSHI_EFAULT;
    return 0;
}

int64_t win_load_library(uint64_t user_name, uint64_t user_out)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_WINDOWS)
        return -TUSHI_EPERM;
    char name[32];
    int rc = win_copy_name(user_name, name, sizeof(name));
    if (rc != 0)
        return rc;
    process_t *p = t->proc;
    mutex_lock(&g_exec_mutex);
    win_module_t *mod = NULL;
    int newly = 0;
    rc = win_load_dll(p, name, 0, 0, t->gs_base, &mod, &newly);
    int64_t result = rc != 0 ? rc : (int64_t)mod->base;
    if (rc == 0 && win_fill_info(mod, newly, user_out) != 0)
        result = -TUSHI_EFAULT;
    mutex_unlock(&g_exec_mutex);
    return result;
}

int64_t win_free_library(uint64_t base, uint64_t phase, uint64_t user_out)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_WINDOWS)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    mutex_lock(&g_exec_mutex);
    win_module_t *m = win_module_by_base(p, base);
    if (!m || m->base == p->image_base) {
        mutex_unlock(&g_exec_mutex);
        return -TUSHI_EINVAL;
    }
    if (phase == 0) {
        /* Prepare: report whether this free unmaps, so the
         * wrapper can run detach callbacks first. */
        int will_unload = m->refcount <= 1 && !m->static_import;
        int rc = win_fill_info(m, will_unload, user_out);
        mutex_unlock(&g_exec_mutex);
        return rc;
    }
    /* Commit. */
    int64_t result = 0;
    if (--m->refcount <= 0 && !m->static_import) {
        if (m->tls_index >= 0) {
            uint64_t block_va = WIN_TLS_BLOCK_BASE +
                                (uint64_t)m->tls_index * 0x10000ULL;
            uint64_t block_size = align_up(m->tls_template_size +
                                           m->tls_zero_fill, PAGE);
            win_unmap_range(p, block_va,
                            block_size ? block_size : PAGE);
            uint64_t zero = 0;
            if (t->gs_base) {
                proc_write_bytes(p, t->gs_base + TEB_TLS_SLOTS_OFF +
                                        (uint64_t)m->tls_index * 8,
                                 &zero, 8);
                uint64_t bitmap = 0;
                proc_read_bytes(p, t->gs_base + TEB_TLS_BITMAP_OFF,
                                &bitmap, 8);
                bitmap &= ~(1ULL << m->tls_index);
                proc_write_bytes(p, t->gs_base + TEB_TLS_BITMAP_OFF,
                                 &bitmap, 8);
            }
        }
        win_unmap_range(p, m->base, m->size);
        klog(LOG_INFO, "exec", "DLL %s unmapped", m->name);
        memset(m, 0, sizeof(*m));
    } else if (m->refcount < 0) {
        m->refcount = 0;
        result = -TUSHI_EINVAL;
    }
    mutex_unlock(&g_exec_mutex);
    return result;
}

int64_t win_get_module(uint64_t user_name, uint64_t user_out)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_WINDOWS)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    if (!user_name) {
        win_module_t *exe = win_module_by_base(p, p->image_base);
        if (exe)
            win_fill_info(exe, 0, user_out);
        return (int64_t)p->image_base;
    }
    char name[32];
    int rc = win_copy_name(user_name, name, sizeof(name));
    if (rc != 0)
        return rc;
    win_module_t *m = win_module_find(p, name);
    if (!m)
        return -TUSHI_ENOENT;
    win_fill_info(m, 0, user_out);
    return (int64_t)m->base;
}

int64_t win_get_proc(uint64_t base, uint64_t user_name_or_ord,
                     uint64_t user_out)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_WINDOWS)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    win_module_t *m = win_module_by_base(p, base);
    if (!m)
        return -TUSHI_EINVAL;
    uint64_t va = 0;
    int rc;
    if (user_name_or_ord <= 0xffffULL) {
        rc = win_export_lookup_mapped(p, m, NULL,
                                      (uint32_t)user_name_or_ord, &va);
    } else {
        char name[128];
        int i = 0;
        for (; i < 127; i++) {
            char c;
            if (copy_from_user(&c, user_name_or_ord + (uint64_t)i,
                               1) != 0)
                return -TUSHI_EFAULT;
            name[i] = c;
            if (c == '\0')
                break;
        }
        if (i == 127)
            return -TUSHI_EINVAL;
        rc = win_export_lookup_mapped(p, m, name, 0, &va);
    }
    if (rc != 0)
        return rc;
    if (user_out && copy_to_user(user_out, &va, 8) != 0)
        return -TUSHI_EFAULT;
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
static process_t *proc_begin_stack(const char *name, int uid, int gid,
                             uint32_t caps, int parent_pid, int *err,
                             int with_stack)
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
    p->refcount = 1;
    for (int i = 0; i < TASK_FD_MAX; i++) {
        p->fds[i] = i < 3 ? FD_CONSOLE_BASE - i : FD_CLOSED;
        p->fd_flags[i] = 0;
    }
    t->fds = p->fds;
    t->fd_flags = p->fd_flags;
    mutex_init(&p->fd_mutex);
    t->fd_mutex = &p->fd_mutex;
    for (int i = 0; i < 16; i++)
        p->rlim[i][0] = p->rlim[i][1] = UINT64_MAX;
    p->rlim[3][0] = p->rlim[3][1] = USER_STACK_PAGES * PAGE;
    p->rlim[7][0] = p->rlim[7][1] = TASK_FD_MAX;
    p->rlim[9][0] = p->rlim[9][1] = 64ULL * 1024 * 1024;
    p->leader_pid = t->id;
    t->is_user = 1;
    t->proc = p;
    t->uid = uid;
    t->gid = gid;
    t->caps = caps;
    t->parent_pid = parent_pid;
    /* Only init (kernel, pid 1) spawns with parent_pid==1; the
     * spawn syscall always passes the caller's own pid and fork/
     * clone pass the parent's, so this cannot be forged. Orphans
     * reparented to pid 1 later keep session_leader==0. */
    t->session_leader = parent_pid == 1;
    /* Process group/session (M16): inherit from a user parent
     * (fork, native spawn); init/kernel-spawned processes start
     * their own group+session, like a session leader from init.
     * did_exec: spawn/create images count as exec'd for the
     * parent-setpgid EACCES rule; fork clears it. */
    {
        task_t *par = parent_pid > 1 ? task_by_pid(parent_pid)
                                     : NULL;
        if (par && par->is_user) {
            t->pgid = par->pgid;
            t->sid = par->sid;
        }
        t->did_exec = 1;
    }
    p->mmap_next = aslr_mmap_next();
    p->stack_top = with_stack ? aslr_stack_top() : 0;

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
    for (uint32_t i = 0; with_stack && i < USER_STACK_PAGES; i++) {
        uint64_t va = p->stack_top - (uint64_t)(i + 1) * PAGE;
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
    /* Capture before task_start: the child may run, exit and be
     * reaped (orphan idle reap / sibling waiter) before this
     * returns, and process_reap memsets p (p->task -> NULL).
     * Dereferencing p after start was a null-deref panic under
     * BusyBox fork/exec churn. */
    int pid = p->task->id;
    klog(LOG_INFO, "proc",
         "created %s pid=%u pers=%u uid=%u gid=%u caps=%u entry=%x",
         p->task->name, (uint64_t)pid,
         (uint64_t)p->task->personality, (uint64_t)p->task->uid,
         (uint64_t)p->task->gid, (uint64_t)p->task->caps, p->entry);
    task_start(p->task);
    return pid;
}

int process_create(const uint8_t *elf, uint64_t elf_size, uint64_t arg,
                   const char *name)
{
    int err = 0;
    /* Embedded self-test programs run unprivileged (M11). */
    process_t *p = proc_begin_stack(name, 1000, 1000, 0, 0, &err, 1);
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
    p->user_stack_top = p->stack_top - 8; /* rsp%16==8 legacy */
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
    /* Main image, interp, and DLL import depths 0..4 (M11):
     * pre-allocating the kernel page tables here keeps the
     * frame accounting of later execs exact. Each region
     * also probes +2 MiB: images up to EXEC_IMAGE_MAX
     * (4 MiB) cross into a second PT page, and the first
     * >2 MiB main images (CPython 4.17 MB SWARM2 track C;
     * git 3.9 MiB SWARM3 track B; cairo-test 2.6 MiB SWARM3
     * track C) otherwise retained exactly 1 PT frame that
     * M6 accounting reported as a leak. */
    const uint64_t vas[14] = {
        EXEC_SCRATCH, EXEC_SCRATCH + 0x200000ULL,
        EXEC_SCRATCH_DLL, EXEC_SCRATCH_DLL + 0x200000ULL,
        EXEC_SCRATCH_DLL + 0x800000ULL,
        EXEC_SCRATCH_DLL + 0x800000ULL + 0x200000ULL,
        EXEC_SCRATCH_DLL + 2 * 0x800000ULL,
        EXEC_SCRATCH_DLL + 2 * 0x800000ULL + 0x200000ULL,
        EXEC_SCRATCH_DLL + 3 * 0x800000ULL,
        EXEC_SCRATCH_DLL + 3 * 0x800000ULL + 0x200000ULL,
        EXEC_SCRATCH_DLL + 4 * 0x800000ULL,
        EXEC_SCRATCH_DLL + 4 * 0x800000ULL + 0x200000ULL,
        EXEC_SCRATCH_DLL + 5 * 0x800000ULL,
        EXEC_SCRATCH_DLL + 5 * 0x800000ULL + 0x200000ULL,
    };
    for (int i = 0; i < 14; i++) {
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
        }
    }
    /* Kernel-stack slots (M12): a slot used for the first time
     * allocates a kernel page-table page (1 PT covers 2 slots)
     * that is never freed, which frame accounting would report
     * as a leak when concurrency first reaches that slot.
     * Pre-create every slot's tables the same way. A slot in
     * use already has its tables: kernel_map fails and the
     * probe frame is freed. */
    for (int slot = 0; slot < TASK_MAX; slot += 2) {
        uint64_t va = KSTACK_BASE + (uint64_t)slot * KSTACK_SLOT +
                      PAGE;
        uint64_t pa = frame_alloc_zero();
        if (!pa)
            return;
        if (kernel_map(va, pa,
                       VMM_PRESENT | VMM_WRITE | VMM_NX) == 0) {
            uint64_t old = 0;
            if (kernel_unmap(va, &old) == 0) {
                hal_invlpg(va);
                frame_free(old);
            }
        } else {
            frame_free(pa);
        }
    }
}

/* Load a program image (ELF native/Linux or PE Windows) into a
 * fresh process_t whose task is already attached (spawn: new
 * task; execve: the calling task, borrowed). On failure the
 * caller frees the image; nothing in the task is committed
 * except gs_base for PE (execve saves/restores it). Personality
 * is reported, not applied. argv/envp are kernel copies; envp
 * NULL selects the spawn default environment. */
static int load_program_image(process_t *p, const char *path,
                              int argc, const char *const *argv,
                              int envc, const char *const *envp,
                              uint64_t force_base,
                              int *personality_out)
{
    tushi_stat_t st;
    int rc = vfs_stat_kernel(path, &st);
    if (rc != 0)
        return rc;
    if (st.is_dir)
        return -TUSHI_EACCES; /* Linux execve on a directory */
    /* /proc cmdline (M14): record argv as loaded. On execve
     * this is the staging image, committed only on success;
     * on spawn failure the process is discarded. */
    {
        uint32_t n = 0;
        if (argc > 0 && argv) {
            for (int i = 0; i < argc && argv[i]; i++) {
                uint64_t l = kstrlen(argv[i]) + 1;
                if (n + l > sizeof(p->cmdline))
                    l = sizeof(p->cmdline) - n;
                memcpy(p->cmdline + n, argv[i], (size_t)l);
                n += (uint32_t)l;
                if (n >= sizeof(p->cmdline))
                    break;
            }
        } else {
            uint64_t l = kstrlen(path) + 1;
            if (l > sizeof(p->cmdline))
                l = sizeof(p->cmdline);
            memcpy(p->cmdline, path, (size_t)l);
            n = (uint32_t)l;
        }
        p->cmdline_len = n;
    }
    if (!vfs_exec_allowed(p->task->uid, p->task->gid, st.perms,
                          st.owner_uid, st.owner_gid))
        return -TUSHI_EACCES;
    rc = vfs_ancestors_ok_kernel(path, p->task->uid, p->task->gid);
    if (rc != 0)
        return rc;

    mutex_lock(&g_exec_mutex);
    uint8_t *buf = NULL;
    uint64_t size = 0;
    int nframes = 0;
    rc = scratch_load(path, EXEC_SCRATCH, &buf, &size,
                      &nframes);
    if (rc != 0) {
        mutex_unlock(&g_exec_mutex);
        return rc;
    }
    /* TOCTOU: re-check the file actually loaded. */
    {
        tushi_stat_t st2;
        if (vfs_stat_kernel(path, &st2) != 0 ||
            st2.inode != st.inode || st2.size != size ||
            !vfs_exec_allowed(p->task->uid, p->task->gid, st2.perms,
                              st2.owner_uid, st2.owner_gid)) {
            scratch_free(EXEC_SCRATCH, nframes);
            mutex_unlock(&g_exec_mutex);
            return -TUSHI_EACCES;
        }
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
        if (info.has_dynamic && !info.has_tushi_note &&
            !info.has_interp && info.type != 3) {
            /* ET_EXEC with PT_DYNAMIC but no interpreter cannot
             * self-relocate. ET_DYN static-PIE (musl -static-pie)
             * self-relocates from AT_PHDR and runs (M13). */
            klog(LOG_WARN, "exec",
                 "ELF %s needs dynamic relocations, unsupported",
                 path);
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        uint64_t bias = (info.type == 3 && info.load_min < PAGE)
                            ? aslr_pie_bias(info.load_max,
                                            BRK_WINDOW,
                                            PIE_MAIN_MIN,
                                            PIE_INTERP_MIN)
                            : 0;
        uint64_t entry = 0;
        rc = load_elf_image(p, buf, size, bias, &info, &entry);
        if (rc != 0)
            goto out_fail;
        uint64_t main_entry = entry;
        uint64_t interp_base = 0;
        if (info.has_interp) {
            /* Dynamic ELF (M13): PT_INTERP is a VFS path like on
             * Linux -- our ld-tushi, the real ld-musl, or any
             * other interpreter file. The kernel validates the
             * path shape, existence, exec permission for this
             * uid/gid (ancestors included) and that the interp
             * itself is a well-formed ET_DYN with no PT_INTERP of
             * its own and no Tushi note. Missing interp = ENOENT,
             * non-executable = EACCES, malformed = ENOEXEC, like
             * Linux; never a fake run. The interp runs with the
             * caller's uid/gid and caps already cleared at exec
             * commit, so pointing PT_INTERP at a file grants
             * nothing the caller could not exec directly. */
            if (info.has_tushi_note ||
                !elf64_interp_path_ok(info.interp)) {
                klog(LOG_WARN, "exec",
                     "dynamic ELF %s interp=%s malformed",
                     path, info.interp);
                rc = -TUSHI_ENOEXEC;
                goto out_fail;
            }
            tushi_stat_t ist;
            rc = vfs_stat_kernel(info.interp, &ist);
            if (rc != 0)
                goto out_fail; /* ENOENT: interp missing */
            if (ist.is_dir ||
                !vfs_exec_allowed(p->task->uid, p->task->gid,
                                  ist.perms, ist.owner_uid,
                                  ist.owner_gid) ||
                vfs_ancestors_ok_kernel(info.interp, p->task->uid,
                                        p->task->gid) != 0) {
                rc = -TUSHI_EACCES;
                goto out_fail;
            }
            uint8_t *ibuf = NULL;
            uint64_t isize = 0;
            int inframes = 0;
            rc = scratch_load(info.interp, EXEC_SCRATCH_DLL,
                              &ibuf, &isize, &inframes);
            if (rc == 0) {
                /* TOCTOU: re-check the interp actually loaded,
                 * exactly like the main image (review M13 M4). */
                tushi_stat_t ist2;
                if (vfs_stat_kernel(info.interp, &ist2) != 0 ||
                    ist2.inode != ist.inode ||
                    ist2.size != isize ||
                    !vfs_exec_allowed(p->task->uid, p->task->gid,
                                      ist2.perms, ist2.owner_uid,
                                      ist2.owner_gid) ||
                    vfs_ancestors_ok_kernel(info.interp,
                                            p->task->uid,
                                            p->task->gid) != 0)
                    rc = -TUSHI_EACCES;
            }
            if (rc == 0) {
                elf64_info_t iinfo;
                elf64_segment_t isegs[ELF64_MAX_SEGMENTS];
                int inseg = 0;
                if (elf64_parse(ibuf, isize, &iinfo, isegs,
                                &inseg) != 0 ||
                    iinfo.type != 3 || iinfo.has_interp ||
                    iinfo.has_tushi_note)
                    rc = -TUSHI_ENOEXEC;
                else {
                    /* Interp range must not collide with the
                     * main image or the brk growth window, at
                     * page granularity (review M13 M4): mapping
                     * rounds to pages, so byte ranges that only
                     * share a page still collide. */
                    uint64_t ibias = aslr_pie_bias(
                        iinfo.load_max, 0, PIE_INTERP_MIN,
                        PIE_INTERP_LIMIT);
                    uint64_t i0 = ibias + iinfo.load_min;
                    uint64_t i1 = ibias + iinfo.load_max;
                    uint64_t m0 = bias + info.load_min;
                    uint64_t m1 = bias + info.load_max;
                    uint64_t brk0 = align_up(m1, PAGE);
                    if (elf64_page_ranges_overlap(i0, i1, m0, m1) ||
                        elf64_page_ranges_overlap(
                            i0, i1, brk0,
                            brk0 + 16ULL * 1024 * 1024))
                        rc = -TUSHI_ENOEXEC;
                    else {
                        rc = load_elf_image(p, ibuf, isize,
                                            ibias, &iinfo, &entry);
                        if (rc == 0)
                            /* AT_BASE is the load bias, not
                             * bias+load_min (review M13 M4). */
                            interp_base = ibias;
                    }
                }
                scratch_free(EXEC_SCRATCH_DLL, inframes);
                inframes = 0;
            }
            if (rc != 0) {
                if (inframes)
                    scratch_free(EXEC_SCRATCH_DLL, inframes);
                goto out_fail;
            }
            klog(LOG_INFO, "exec",
                 "dynamic ELF %s via interp=%s base=%x "
                 "main_entry=%x",
                 path, info.interp, interp_base, main_entry);
        }
        p->entry = entry;
        p->image_base = bias + info.load_min;
        p->brk_base = p->brk_cur =
            align_up(bias + info.load_max, PAGE);
        *personality_out = info.has_tushi_note
                               ? PERSONALITY_NATIVE
                               : PERSONALITY_LINUX;
        if (*personality_out == PERSONALITY_LINUX) {
            /* Kernel rt_sigreturn restorer stub page (RX):
             * mov rax,15; syscall; int3. */
            vmm_t v;
            proc_vmm(p, &v);
            rc = map_user_page(p, &v, SIG_RESTORER_VA,
                               VMM_PRESENT | VMM_USER);
            if (rc != 0)
                goto out_fail;
            static const uint8_t stub[] = {
                0x48, 0xc7, 0xc0, 15, 0, 0, 0, /* mov rax,15 */
                0x0f, 0x05,                    /* syscall */
                0xcc,                          /* int3 */
            };
            if (proc_write_bytes(p, SIG_RESTORER_VA, stub,
                                 sizeof(stub)) != 0) {
                rc = -TUSHI_ENOEXEC;
                goto out_fail;
            }
            p->sig_restorer_va = SIG_RESTORER_VA;
        }
        const char *argv_default[1];
        if (argc == 0) {
            argv_default[0] = path;
            argv = argv_default;
            argc = 1;
        }
        uint64_t rsp = build_user_stack(p, argc, argv, envc, envp,
                                        p->task->uid, p->task->gid,
                                        &info, bias,
                                        main_entry, interp_base,
                                        path);
        if (!rsp) {
            rc = -TUSHI_ENOMEM;
            goto out_fail;
        }
        p->user_stack_top = rsp;
        p->arg = (uint64_t)argc;
        p->arg2 = rsp + 8; /* argv array */
    } else if (is_pe) {
        uint64_t entry = 0, base = 0;
        rc = load_pe_image(p, buf, size, force_base,
                           path_basename(path), &entry, &base);
        if (rc != 0)
            goto out_fail;
        p->entry = entry;
        *personality_out = PERSONALITY_WINDOWS;
        /* Fake return address 0 at [rsp], rsp%16==8 like a call. */
        uint64_t zero = 0;
        if (proc_write_bytes(p, p->stack_top - 8, &zero, 8) != 0) {
            rc = -TUSHI_ENOEXEC;
            goto out_fail;
        }
        p->user_stack_top = p->stack_top - 8;
        p->arg = base;   /* RCX = image base */
        p->arg2 = p->peb; /* RDX = PEB */
    } else {
        rc = -TUSHI_ENOEXEC;
        goto out_fail;
    }

    scratch_free(EXEC_SCRATCH, nframes);
    mutex_unlock(&g_exec_mutex);
    return 0;

out_fail:
    scratch_free(EXEC_SCRATCH, nframes);
    mutex_unlock(&g_exec_mutex);
    return rc;
}

int process_spawn(const spawn_opts_t *opts)
{
    if (!opts || !opts->path || opts->argc < 0 || opts->argc > 15)
        return -TUSHI_EINVAL;
    int err = 0;
    process_t *p = proc_begin_stack(path_basename(opts->path),
                                    opts->uid, opts->gid, opts->caps,
                                    opts->parent_pid, &err, 1);
    if (!p)
        return err;
    /* Inherit cwd/umask from the spawning task when there is one
     * (M12); init-spawned services keep the defaults. */
    task_t *parent = opts->parent_pid > 1
                         ? task_by_pid(opts->parent_pid)
                         : NULL;
    if (parent) {
        memcpy(p->task->cwd, parent->cwd, sizeof(p->task->cwd));
        p->task->cwd_inode = parent->cwd_inode;
        p->task->cwd_generation = parent->cwd_generation;
        p->task->cwd_valid = parent->cwd_valid;
        p->task->umask = parent->umask;
    }
    int personality = PERSONALITY_NATIVE;
    int rc = load_program_image(p, opts->path, opts->argc, opts->argv,
                                0, NULL, opts->force_base,
                                &personality);
    if (rc != 0)
        return proc_fail(p, rc);
    p->task->personality = personality;
    return proc_start(p);
}



/* Fresh image without a task (execve): PML4 + user stack.
 * p->task is borrowed from the caller for loader checks. */
static process_t *proc_alloc_image(task_t *borrowed, int *err)
{
    process_t *p = proc_slot_alloc();
    if (!p) {
        *err = -TUSHI_ENOMEM;
        return NULL;
    }
    p->task = borrowed;
    p->refcount = 1;
    p->leader_pid = borrowed->id;
    p->mmap_next = aslr_mmap_next();
    p->stack_top = aslr_stack_top();
    mutex_init(&p->fd_mutex); /* itimer stays disarmed (M2) */
    uint64_t pml4 = frame_alloc_zero();
    if (!pml4 || proc_track(p, pml4) != 0) {
        if (pml4)
            frame_free(pml4);
        memset(p, 0, sizeof(*p));
        *err = -TUSHI_ENOMEM;
        return NULL;
    }
    p->pml4_phys = pml4;
    uint64_t *dst = phys_ptr(pml4);
    uint64_t *src = phys_ptr(kernel_pml4_phys());
    for (int i = 256; i < 512; i++)
        dst[i] = src[i];
    vmm_t v;
    proc_vmm(p, &v);
    for (uint32_t i = 0; i < USER_STACK_PAGES; i++) {
        uint64_t va = p->stack_top - (uint64_t)(i + 1) * PAGE;
        if (map_user_page(p, &v, va,
                          VMM_PRESENT | VMM_USER | VMM_WRITE |
                              VMM_NX) != 0) {
            for (int j = 0; j < p->frame_count; j++)
                if (p->frames[j])
                    frame_free(p->frames[j]);
            memset(p, 0, sizeof(*p));
            *err = -TUSHI_ENOMEM;
            return NULL;
        }
    }
    return p;
}

static void proc_free_image(process_t *p)
{
    for (int i = 0; i < p->frame_count; i++)
        if (p->frames[i])
            frame_free(p->frames[i]);
    memset(p, 0, sizeof(*p));
}

int process_execve(const char *path, int argc,
                   const char *const *argv, int envc,
                   const char *const *envp)
{
    task_t *t = task_current();
    if (!t->is_user || !path)
        return -TUSHI_EPERM;
    process_t *op = t->proc;
    if (t->is_thread || t->tgid != t->id)
        return -TUSHI_ENOSYS; /* non-leader exec: declared */
    if (op->fb_va)
        return -TUSHI_ENOSYS; /* display server cannot exec */
    for (int i = 0; i < PROCESS_MAX_SHM; i++)
        if (op->shm_maps[i].va)
            return -TUSHI_ENOSYS; /* shm surfaces: declared */
    /* Claim the exec gate atomically: EAGAIN here (another
     * exec, or a fork/clone creation in flight) is the last
     * failure that leaves every thread alive and the image
     * intact (review H3). */
    {
        uint64_t fl = hal_read_rflags();
        hal_cli();
        int busy = op->exec_busy || op->gate_users > 0;
        if (!busy)
            op->exec_busy = 1;
        if (fl & (1ULL << 9))
            hal_sti();
        if (busy)
            return -TUSHI_EAGAIN;
    }

    int err = 0;
    process_t *np = proc_alloc_image(t, &err);
    if (!np) {
        op->exec_busy = 0;
        return err;
    }
    /* Loader may touch gs_base (PE TEB) before failing: save. */
    uint64_t saved_gs = t->gs_base;
    int personality = PERSONALITY_NATIVE;
    int rc = load_program_image(np, path, argc, argv, envc, envp, 0,
                                &personality);
    /* The argv/envp staging strings are consumed by the loader;
     * release the staging mutex before de-exec so no sibling (or
     * other process) can park on it while we wait (review H3).
     * The unlock is owner-checked, so the caller's final unlock
     * on the failure path is a no-op. */
    {
        void linux_exec_staging_unlock(void); /* syscall.c */
        linux_exec_staging_unlock();
    }
    if (rc != 0) {
        t->gs_base = saved_gs;
        proc_free_image(np);
        op->exec_busy = 0;
        return rc; /* original image and threads fully intact */
    }
    /* De-exec: the new image is known good. SIGKILL every other
     * thread, re-scanning each tick (a thread that was blocked
     * in a syscall dies at its return boundary; sleepers wake
     * with EINTR), reap zombies ourselves (they are not wait4
     * children), and wait until none remain. There is no
     * timeout: reporting EAGAIN after killing some threads
     * would break the rollback contract, and every blocking
     * path a sibling can be in is EINTR-aware or bounded by a
     * mutex whose holder is not us (we hold no lock here). */
    if (op->refcount > 1) {
        int waited = 0;
        while (op->refcount > 1) {
            for (int i = 0; i < TASK_MAX; i++) {
                task_t *o = task_by_index(i);
                if (!o || o == t || o->proc != op)
                    continue;
                if (o->state == TASK_ZOMBIE) {
                    int code, sig;
                    task_wait_nohang_ex(o->id, &code, &sig);
                } else {
                    signal_send(o, 9 /* SIGKILL */);
                    if (o->state == TASK_SLEEPING)
                        o->state = TASK_RUNNABLE;
                }
            }
            if (op->refcount <= 1)
                break;
            task_sleep(1);
            if (++waited % 500 == 0)
                klog(LOG_WARN, "proc",
                     "execve de-exec waiting %u ticks refcount=%u",
                     (uint64_t)waited, (uint64_t)op->refcount);
        }
    }
    /* Commit. Signal dispositions: caught -> SIG_DFL, SIG_IGN
     * and SIG_DFL preserved (Linux execve rules). The alternate
     * signal stack is disabled by execve (Linux). */
    t->altstack_sp = 0;
    t->altstack_size = 0;
    memcpy(np->sigactions, op->sigactions, sizeof(np->sigactions));
    for (int i = 0; i < PROCESS_MAX_SIGNALS; i++) {
        if (np->sigactions[i].handler > 1) {
            np->sigactions[i].handler = 0;
            np->sigactions[i].flags = 0;
            np->sigactions[i].restorer = 0;
            np->sigactions[i].mask = 0;
        }
    }
    {
        int cloexec[TASK_FD_MAX];
        fd_lock(t);
        for (int fd = 0; fd < TASK_FD_MAX; fd++)
            cloexec[fd] = t->fds[fd] != FD_CLOSED &&
                          (t->fd_flags[fd] & FD_FLAG_CLOEXEC);
        fd_unlock(t);
        for (int fd = 0; fd < TASK_FD_MAX; fd++)
            if (cloexec[fd])
                fd_close(t, fd);
    }
    memcpy(np->rlim, op->rlim, sizeof(np->rlim));
    /* Snapshot the surviving table under the old fd_mutex
     * (siblings are dead, but the lock is the declared owner
     * of the table). np->itimer_* stay zero: ITIMER_REAL is
     * disarmed by execve (review M13 M2). */
    fd_lock(t);
    memcpy(np->fds, op->fds, sizeof(np->fds));
    memcpy(np->fd_flags, op->fd_flags, sizeof(np->fd_flags));
    fd_unlock(t);
    t->fds = np->fds;
    t->fd_flags = np->fd_flags;
    t->fd_mutex = &np->fd_mutex;
    t->robust_list = 0; /* cleared by execve (review M13 M2) */
    t->robust_list_len = 0;
    np->task = t;
    t->proc = np;
    t->pml4_phys = np->pml4_phys;
    t->personality = personality;
    t->fs_base = 0;
    if (personality != PERSONALITY_WINDOWS)
        t->gs_base = 0; /* PE loader already set the new TEB */
    t->caps = 0; /* spawn grants never survive exec (review M1);
                    uid 0 keeps implicit root caps, so
                    NO_NEW_PRIVS is always respected */
    t->clear_tid_addr = 0;
    t->did_exec = 1;
    t->resume.valid = 0;
    t->exit_signal = 0;
    t->group_exit_pending = 0;
    t->in_kernel = 0; /* dispatch never returns to clear it */
    {
        const char *base = path_basename(path);
        memset(t->name, 0, sizeof(t->name));
        int i = 0;
        for (; i < TASK_NAME_MAX - 1 && base[i]; i++)
            t->name[i] = base[i];
        t->name[i] = '\0';
    }
    hal_write_cr3(np->pml4_phys);
    shared_drop_all(op); /* MAP_SHARED writeback (M16) */
    display_process_exit(op);
    proc_free_image(op);
    klog(LOG_INFO, "proc", "execve %s pid=%u pers=%u entry=%x",
         t->name, (uint64_t)t->id, (uint64_t)personality,
         np->entry);
    process_enter_current();
}

_Noreturn void process_enter_current(void)
{
    task_t *t = task_current();
    process_t *p = t->proc;
    klog(LOG_INFO, "proc", "entering ring3 %s pid=%u pers=%u",
         t->name, (uint64_t)t->id, (uint64_t)t->personality);
    hal_wrmsr(0xC0000100u, t->fs_base);
    hal_wrmsr(0xC0000101u, t->gs_base);
    if (t->resume.valid)
        enter_user_frame(&t->resume);
    enter_user(p->entry, p->user_stack_top, p->arg, p->arg2);
}

void process_close_fds_on_exit(task_t *t)
{
    process_t *p = t->proc;
    if (p && p->refcount <= 1)
        fd_close_all(t);
}

void process_reap(task_t *t)
{
    process_t *p = t->proc;
    if (!p)
        return;
    t->proc = NULL;
    if (--p->refcount > 0)
        return; /* other threads still own the address space */
    fd_close_all(t); /* shared table: last thread closes (M13) */
    shared_drop_all(p); /* MAP_SHARED writeback (M16) */
    display_process_exit(p); /* release FB claim + shm refs (M7) */
    for (int i = 0; i < p->frame_count; i++)
        if (p->frames[i])
            frame_free(p->frames[i]);
    memset(p, 0, sizeof(*p));
}

/* ---------------- mmap / munmap / brk ---------------- */

/* First-fit hole search in the mmap arena (review M13 M3): a
 * MAP_FIXED mapping high in the arena must not poison the bump
 * pointer for later plain mmaps, and munmap holes are reused.
 * Scans from the bump hint upward, then wraps to MMAP_BASE.
 * Returns the VA or 0 when no hole of span fits. */
static uint64_t arena_find_free(process_t *p, uint64_t span)
{
    vmm_t v;
    proc_vmm(p, &v);
    for (int pass = 0; pass < 2; pass++) {
        uint64_t cand = pass == 0 ? p->mmap_next : MMAP_BASE;
        uint64_t limit = pass == 0 ? MMAP_LIMIT : p->mmap_next;
        if (cand < MMAP_BASE)
            cand = MMAP_BASE;
        cand = align_up(cand, PAGE);
        while (cand + span >= cand && cand + span <= limit) {
            uint64_t clash = 0;
            for (uint64_t a = cand; a < cand + span; a += PAGE) {
                uint64_t pte = 0;
                if (vmm_walk_leaf(&v, a, &pte) == 0 &&
                    (pte & VMM_USER)) {
                    clash = a;
                    break;
                }
            }
            if (!clash)
                return cand;
            cand = clash + PAGE; /* jump past the occupied page */
        }
    }
    return 0;
}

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
    uint64_t va = arena_find_free(p, span);
    if (!va)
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
    process_t *p = t->proc;
    int in_arena = addr >= MMAP_BASE && addr < MMAP_LIMIT &&
                   len <= MMAP_LIMIT - addr;
    int in_brk = p->brk_base && addr >= p->brk_base &&
                 addr < p->brk_base + 16ULL * 1024 * 1024 &&
                 len <= p->brk_base + 16ULL * 1024 * 1024 - addr;
    if (!in_arena && !in_brk)
        return -TUSHI_EINVAL;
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
    /* MAP_SHARED file mapping (M16): only a whole-mapping
     * munmap, with writeback; partial overlap is EINVAL
     * declared rather than a silent split. */
    for (int i = 0; i < PROCESS_MAX_SHARED; i++) {
        if (!p->shared_maps[i].file)
            continue;
        uint64_t s0 = p->shared_maps[i].va;
        uint64_t s1 = s0 + p->shared_maps[i].pages * PAGE;
        if (addr == s0 && end == s1)
            return process_munmap_shared(p, i);
        if (addr < s1 && s0 < end)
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
    uint64_t span = pages * PAGE;
    uint64_t va = arena_find_free(p, span);
    if (!va)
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
    if (addr > p->brk_cur && addr - p->brk_base > p->rlim[9][0])
        return (int64_t)p->brk_cur; /* RLIMIT_AS (review M13 M1),
                                       per-region like mmap */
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

/* Review: validate+memcpy was not atomic against a sibling
 * thread munmap/mprotect-ing the buffer while this task was
 * preempted mid-copy: the kernel then faulted in ring 0 (panic)
 * or wrote a remapped page. Tasks run only on the BSP, so copy
 * one page-chunk at a time with interrupts off (no preemption,
 * sibling cannot run) and revalidate every chunk. */
static int copy_user_chunked(uint64_t user, void *kern, uint64_t len,
                             int to_user)
{
    uint64_t done = 0;
    while (done < len) {
        uint64_t cur = user + done;
        uint64_t chunk = PAGE - (cur & (PAGE - 1));
        if (chunk > len - done)
            chunk = len - done;
        if (!user_pages_ok(cur, chunk, to_user))
            return -TUSHI_EFAULT;
        uint64_t flags = hal_read_rflags();
        hal_cli();
        /* The one sanctioned ring-0 access to user pages:
         * open the SMAP window for exactly this validated,
         * interrupt-masked chunk, then close it. Some
         * callers pass a user VA as the "kernel" side too
         * (memfd map_addr); AC covers both. */
        if (g_smap_enabled)
            hal_stac();
        if (to_user)
            memcpy((void *)(uintptr_t)cur,
                   (const uint8_t *)kern + done, (size_t)chunk);
        else
            memcpy((uint8_t *)kern + done,
                   (const void *)(uintptr_t)cur, (size_t)chunk);
        if (g_smap_enabled)
            hal_clac();
        if (flags & (1ULL << 9))
            hal_sti();
        done += chunk;
    }
    return 0;
}

int copy_from_user(void *dst, uint64_t user_src, uint64_t len)
{
    if (!tushi_user_range_ok(user_src, len))
        return -TUSHI_EFAULT;
    return copy_user_chunked(user_src, dst, len, 0);
}

int copy_to_user(uint64_t user_dst, const void *src, uint64_t len)
{
    if (!tushi_user_range_ok(user_dst, len))
        return -TUSHI_EFAULT;
    return copy_user_chunked(user_dst, (void *)src, len, 1);
}

/* ---------------- user fault termination ---------------- */

int handle_user_exception(regs_t *r)
{
    if ((r->cs & 3) != 3)
        return 0;
    task_t *t = task_current();
    uint64_t cr2 = (r->int_no == 14) ? hal_read_cr2() : 0;
    /* Linux personality: a ring-3 fault is a signal first. With
     * a handler installed the process may recover (sigreturn);
     * without one it dies by that signal, wait status included. */
    if (t->personality == PERSONALITY_LINUX) {
        int sig = r->int_no == 0 ? 8 :   /* SIGFPE */
                  r->int_no == 6 ? 4 :   /* SIGILL */
                  r->int_no == 3 ? 5 : 11; /* SIGTRAP / SIGSEGV */
        if (signal_deliver_regs(r, sig))
            return 1;
        klog(LOG_WARN, "proc",
             "user fault %s pid=%u vec=%u sig=%u rip=%x cr2=%x: terminated",
             t->name, (uint64_t)t->id, r->int_no, (uint64_t)sig,
             r->rip, cr2);
        serial_puts("USER-FAULT pid=");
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
        serial_puts("\n");
        t->exit_signal = sig;
        task_exit(128 + sig);
    }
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

/* ---------------- M11 fase 5: fork / clone / threads ---------------- */

static void frame_from_syscall(user_frame_t *u, syscall_frame_t *f,
                               uint64_t rax)
{
    memset(u, 0, sizeof(*u));
    u->rax = rax;
    u->rbx = f->rbx; u->rcx = f->rcx; u->rdx = f->rdx;
    u->rsi = f->rsi; u->rdi = f->rdi; u->rbp = f->rbp;
    u->r8 = f->r8; u->r9 = f->r9; u->r10 = f->r10; u->r11 = f->r11;
    u->r12 = f->r12; u->r13 = f->r13; u->r14 = f->r14; u->r15 = f->r15;
    u->rip = f->rcx;
    u->rflags = (f->r11 & ~0x100ULL) | 0x202ULL;
    u->rsp = f->user_rsp;
    u->valid = 1;
}

/* Copy one user page table level recursively (eager fork).
 * va_base is the VA of entry 0 of this table. */
static int fork_copy_level(process_t *child, process_t *parent,
                           uint64_t table_phys,
                           int level, uint64_t va_base)
{
    uint64_t *table = phys_ptr(table_phys);
    int entries = level == 4 ? 256 : 512; /* user half only */
    vmm_t cv;
    proc_vmm(child, &cv);
    for (int i = 0; i < entries; i++) {
        uint64_t e = table[i];
        if (!(e & VMM_PRESENT) &&
            !(level == 1 && (e & VMM_USER) && (e & VMM_ADDR_MASK)))
            continue; /* PROT_NONE leaf still copied */
        uint64_t va = va_base + ((uint64_t)i << (12 + 9 * (level - 1)));
        if (level == 1) {
            if (!(e & VMM_USER))
                continue; /* kernel page in user half: skip */
            if (shared_overlaps(parent, va, va + PAGE))
                continue; /* MAP_SHARED: same frames, remapped
                             by shared_fork_inherit (M16) */
            uint64_t pa = frame_alloc_zero();
            if (!pa || proc_track(child, pa) != 0) {
                if (pa)
                    frame_free(pa);
                return -TUSHI_ENOMEM;
            }
            memcpy(phys_ptr(pa), phys_ptr(e & VMM_ADDR_MASK),
                   (size_t)PAGE);
            uint64_t flags = e & (VMM_PRESENT | VMM_WRITE | VMM_USER |
                                  VMM_NX | VMM_PAT_PTE | VMM_WT | VMM_CD);
            if (vmm_map(&cv, va, pa, flags) != 0) {
                proc_untrack_free(child, pa);
                return -TUSHI_ENOMEM;
            }
            if (!(e & VMM_PRESENT))
                vmm_protect(&cv, va, flags & ~VMM_PRESENT);
        } else {
            if (e & VMM_HUGE)
                return -TUSHI_ENOSYS; /* no huge user pages today */
            int rc = fork_copy_level(child, parent,
                                     e & VMM_ADDR_MASK,
                                     level - 1, va);
            if (rc != 0)
                return rc;
        }
    }
    return 0;
}

int process_fork(syscall_frame_t *frame)
{
    return process_fork_stack(frame, 0);
}

int process_fork_stack(syscall_frame_t *frame, uint64_t child_stack)
{
    task_t *parent = task_current();
    if (!parent->is_user)
        return -TUSHI_EPERM;
    process_t *pp = parent->proc;
    if (pp->fb_va)
        return -TUSHI_ENOSYS; /* display server cannot fork */
    for (int i = 0; i < PROCESS_MAX_SHM; i++)
        if (pp->shm_maps[i].va)
            return -TUSHI_ENOSYS; /* shm surfaces are not inherited */
    if (proc_gate_enter(pp) != 0)
        return -TUSHI_EAGAIN; /* exec in flight (review H3) */
    int err = 0;
    process_t *child = proc_begin_stack(parent->name, parent->uid,
                                        parent->gid, parent->caps,
                                        parent->tgid, &err, 0);
    if (!child) {
        proc_gate_leave(pp);
        return err;
    }
    task_t *ct = child->task;
    ct->did_exec = 0; /* fork child: parent may setpgid it */
    ct->personality = parent->personality;
    ct->fs_base = parent->fs_base;
    ct->gs_base = parent->gs_base;
    ct->blocked_signals = parent->blocked_signals;
    ct->altstack_sp = parent->altstack_sp; /* fork inherits */
    ct->altstack_size = parent->altstack_size;
    memcpy(ct->cwd, parent->cwd, sizeof(ct->cwd));
    ct->cwd_inode = parent->cwd_inode;
    ct->cwd_generation = parent->cwd_generation;
    ct->cwd_valid = parent->cwd_valid;
    ct->umask = parent->umask;
    ct->dumpable = parent->dumpable;
    ct->no_new_privs = parent->no_new_privs;
    /* Pending signals are not inherited; dispositions are. */
    child->entry = pp->entry;
    child->image_base = pp->image_base;
    child->brk_base = pp->brk_base;
    child->brk_cur = pp->brk_cur;
    child->mmap_next = pp->mmap_next;
    child->stack_top = pp->stack_top; /* fork keeps layout */
    child->peb = pp->peb;
    child->teb = pp->teb;
    child->sig_restorer_va = pp->sig_restorer_va;
    child->win_tls_next = pp->win_tls_next;
    child->win_tls_slots_va = pp->win_tls_slots_va;
    memcpy(child->rlim, pp->rlim, sizeof(child->rlim));
    memcpy(child->sigactions, pp->sigactions, sizeof(pp->sigactions));
    memcpy(child->win_modules, pp->win_modules, sizeof(pp->win_modules));
    memcpy(child->cmdline, pp->cmdline, sizeof(child->cmdline));
    child->cmdline_len = pp->cmdline_len;
    fd_table_copy(ct, parent);
    int rc = fork_copy_level(child, pp, pp->pml4_phys, 4, 0);
    if (rc == 0)
        rc = shared_fork_inherit(child, pp);
    if (rc != 0) {
        rc = proc_fail(child, rc);
        proc_gate_leave(pp);
        return rc;
    }
    frame_from_syscall(&ct->resume, frame, 0);
    if (child_stack)
        ct->resume.rsp = child_stack;
    rc = proc_start(child);
    proc_gate_leave(pp);
    return rc;
}

static task_t *thread_task_alloc(task_t *parent, process_t *p)
{
    task_t *t = task_alloc(parent->name, PRIO_NORMAL);
    if (!t)
        return NULL;
    t->is_user = 1;
    t->is_thread = 1;
    t->proc = p;
    t->personality = parent->personality;
    t->uid = parent->uid;
    t->gid = parent->gid;
    t->caps = parent->caps;
    /* Parent is the creating thread: when the leader dies the
     * zombie thread becomes an orphan and idle reaps it (it is
     * not wait4-able, see task_wait_child). */
    t->parent_pid = parent->id;
    t->tgid = parent->tgid;
    t->pgid = parent->pgid;
    t->sid = parent->sid;
    t->did_exec = parent->did_exec;
    t->pml4_phys = p->pml4_phys;
    t->blocked_signals = parent->blocked_signals;
    memcpy(t->cwd, parent->cwd, sizeof(t->cwd));
    t->cwd_inode = parent->cwd_inode;
    t->cwd_generation = parent->cwd_generation;
    t->cwd_valid = parent->cwd_valid;
    t->umask = parent->umask;
    t->dumpable = parent->dumpable;
    t->no_new_privs = parent->no_new_privs;
    t->fds = p->fds; /* CLONE_FILES: shared table (M13) */
    t->fd_flags = p->fd_flags;
    t->fd_mutex = &p->fd_mutex;
    p->refcount++;
    return t;
}

int process_clone_thread(syscall_frame_t *frame, uint64_t child_stack,
                         uint64_t tls_fs, uint64_t clear_tid_addr)
{
    task_t *parent = task_current();
    if (!parent->is_user || !child_stack)
        return -TUSHI_EINVAL;
    process_t *p = parent->proc;
    if (proc_gate_enter(p) != 0)
        return -TUSHI_EAGAIN; /* exec in flight (review H3) */
    task_t *t = thread_task_alloc(parent, p);
    if (!t) {
        proc_gate_leave(p);
        return -TUSHI_ENOMEM;
    }
    t->fs_base = tls_fs;
    t->gs_base = parent->gs_base;
    t->clear_tid_addr = clear_tid_addr;
    frame_from_syscall(&t->resume, frame, 0);
    t->resume.rsp = child_stack;
    task_start(t);
    klog(LOG_INFO, "proc", "clone thread pid=%u tgid=%u",
         (uint64_t)t->id, (uint64_t)t->tgid);
    proc_gate_leave(p);
    return t->id;
}

int process_win_thread(uint64_t entry, uint64_t start, uint64_t param,
                       int *tid_out)
{
    task_t *parent = task_current();
    if (!parent->is_user || parent->personality != PERSONALITY_WINDOWS)
        return -TUSHI_EPERM;
    process_t *p = parent->proc;
    if (proc_gate_enter(p) != 0)
        return -TUSHI_EAGAIN; /* exec in flight (review H3) */
    int gate_rc = 0;
    /* Stack + TEB in the shared address space (mmap bump). */
    int64_t stack = process_mmap(64 * 1024,
                                 TUSHI_PROT_READ | TUSHI_PROT_WRITE);
    if (stack < 0)
        { gate_rc = (int)stack; goto gate_out; }
    int64_t teb = process_mmap(2 * PAGE,
                               TUSHI_PROT_READ | TUSHI_PROT_WRITE);
    if (teb < 0)
        { gate_rc = (int)teb; goto gate_out; }
    task_t *t = thread_task_alloc(parent, p);
    if (!t)
        { gate_rc = -TUSHI_ENOMEM; goto gate_out; }
    uint8_t teb_buf[0x100];
    memset(teb_buf, 0, sizeof(teb_buf));
    uint64_t stack_base = (uint64_t)stack + 64 * 1024;
    uint64_t stack_limit = (uint64_t)stack;
    memcpy(teb_buf + 0x08, &stack_base, 8);
    memcpy(teb_buf + 0x10, &stack_limit, 8);
    uint64_t self = (uint64_t)teb;
    memcpy(teb_buf + 0x30, &self, 8);
    uint64_t slots = (uint64_t)teb + TEB_TLS_SLOTS_OFF;
    memcpy(teb_buf + 0x58, &slots, 8);
    uint64_t upid = (uint64_t)t->tgid;
    uint64_t utid = (uint64_t)t->id;
    memcpy(teb_buf + 0x40, &upid, 8);
    memcpy(teb_buf + 0x48, &utid, 8);
    memcpy(teb_buf + 0x60, &p->peb, 8);
    if (proc_write_bytes(p, (uint64_t)teb, teb_buf, sizeof(teb_buf)) != 0)
        { gate_rc = -TUSHI_EIO; goto gate_out; }
    /* Per-thread TLS: own slot array in the second TEB page,
     * allocation bitmap copied from the leader, and a fresh
     * copy of every module's implicit TLS template. Explicit
     * TlsAlloc values are per-thread (start NULL), as Win32. */
    if (p->teb) {
        uint64_t bitmap = 0;
        proc_read_bytes(p, p->teb + TEB_TLS_BITMAP_OFF, &bitmap, 8);
        proc_write_bytes(p, (uint64_t)teb + TEB_TLS_BITMAP_OFF,
                         &bitmap, 8);
    }
    for (int i = 0; i < PROCESS_MAX_WIN_MODULES; i++) {
        win_module_t *m = &p->win_modules[i];
        if (!m->base || m->tls_index < 0)
            continue;
        uint64_t block_size = align_up(m->tls_template_size +
                                       m->tls_zero_fill, PAGE);
        int64_t block = process_mmap(block_size ? block_size : PAGE,
                                     TUSHI_PROT_READ |
                                     TUSHI_PROT_WRITE);
        if (block < 0)
            { gate_rc = (int)block; goto gate_out; }
        if (m->tls_template_size) {
            uint8_t tmp[4096]; /* stack: CreateThread has no
                                  lock serialising callers */
            uint64_t done = 0;
            while (done < m->tls_template_size) {
                uint64_t chunk = m->tls_template_size - done;
                if (chunk > sizeof(tmp))
                    chunk = sizeof(tmp);
                if (proc_read_bytes(p, m->tls_template_va + done, tmp,
                                    chunk) != 0 ||
                    proc_write_bytes(p, (uint64_t)block + done, tmp,
                                     chunk) != 0)
                    { gate_rc = -TUSHI_EIO; goto gate_out; }
                done += chunk;
            }
        }
        uint64_t block_va = (uint64_t)block;
        proc_write_bytes(p, slots + (uint64_t)m->tls_index * 8,
                         &block_va, 8);
    }
    /* SYSRET consumes RCX for RIP, so start/param travel on the
     * stack: [rsp]=0 return slot, [rsp+8]=start, [rsp+16]=param
     * (kernel32's thread trampoline reads them there). */
    uint64_t zero = 0;
    proc_write_bytes(p, stack_base - 24, &zero, 8);
    proc_write_bytes(p, stack_base - 16, &start, 8);
    proc_write_bytes(p, stack_base - 8, &param, 8);
    t->gs_base = (uint64_t)teb;
    t->fs_base = 0;
    memset(&t->resume, 0, sizeof(t->resume));
    t->resume.rip = entry;
    t->resume.rflags = 0x202;
    t->resume.rsp = stack_base - 24;
    t->resume.rcx = start;
    t->resume.rdx = param;
    t->resume.valid = 1;
    task_start(t);
    *tid_out = t->id;
gate_out:
    proc_gate_leave(p);
    return gate_rc;
}

int process_mprotect(uint64_t addr, uint64_t len, uint64_t prot)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (len == 0 || (addr & (PAGE - 1)) != 0)
        return -TUSHI_EINVAL;
    if ((prot & TUSHI_PROT_WRITE) && (prot & TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL; /* W^X */
    if (prot & ~(uint64_t)(TUSHI_PROT_READ | TUSHI_PROT_WRITE |
                           TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL;
    uint64_t end = align_up(addr + len, PAGE);
    if (end < addr || !tushi_user_range_ok(addr, end - addr))
        return -TUSHI_EINVAL;
    process_t *p = t->proc;
    vmm_t v;
    proc_vmm(p, &v);
    /* Validate first: every page mapped USER, no shm/fb ranges. */
    for (uint64_t a = addr; a < end; a += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk_leaf(&v, a, &pte) != 0 || !(pte & VMM_USER))
            return -TUSHI_ENOMEM; /* ENOMEM like Linux unmapped */
    }
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va)
            continue;
        uint64_t s0 = p->shm_maps[i].va;
        uint64_t s1 = s0 + p->shm_maps[i].pages * PAGE;
        if (addr < s1 && s0 < end)
            return -TUSHI_EINVAL;
    }
    if (p->fb_va) { /* framebuffer: as munmap, review */
        uint64_t s1 = p->fb_va + p->fb_pages * PAGE;
        if (addr < s1 && p->fb_va < end)
            return -TUSHI_EINVAL;
    }
    uint64_t flags = VMM_USER;
    if (prot != 0)
        flags |= VMM_PRESENT;
    if (prot & TUSHI_PROT_WRITE)
        flags |= VMM_WRITE;
    if (!(prot & TUSHI_PROT_EXEC))
        flags |= VMM_NX;
    for (uint64_t a = addr; a < end; a += PAGE) {
        if (vmm_protect(&v, a, flags) != 0)
            return -TUSHI_EINVAL;
        hal_invlpg(a);
    }
    klog(LOG_INFO, "proc", "mprotect %x len=%u prot=%u", addr,
         end - addr, prot);
    return 0;
}

/* Fill [va, va+len) from the pinned open file idx at offset
 * (private copy). The caller holds the fd_pin reference for the
 * whole fill, so a sibling close/reuse cannot redirect it
 * (review M13 H1). */
static int mmap_fill_file(task_t *t, uint64_t va, int idx,
                          uint64_t offset, uint64_t len)
{
    uint8_t buf[4096];
    uint64_t done = 0;
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        int64_t got = vfs_pread_idx(idx, buf, chunk,
                                    offset + done);
        if (got < 0)
            return (int)got;
        if (got == 0)
            break;
        /* The mapping may be RX: write through the page tables. */
        if (proc_write_bytes(t->proc, va + done, buf,
                             (uint64_t)got) != 0)
            return -TUSHI_EIO;
        done += (uint64_t)got;
        if ((uint64_t)got < chunk)
            break;
    }
    return 0;
}

int64_t process_mmap_file(int fd, uint64_t offset, uint64_t len,
                          uint64_t prot)
{
    task_t *t = task_current();
    if (!t->is_user || len == 0)
        return -TUSHI_EINVAL;
    int idx = fd_pin(t, fd, NULL);
    if (idx == FD_CLOSED)
        return -TUSHI_EBADF;
    if (idx < 0) {
        fd_unpin(idx);
        return -TUSHI_EBADF; /* console/pipe are not mappable */
    }
    tushi_stat_t st;
    if (vfs_fstat_idx(idx, &st) != 0) {
        fd_unpin(idx);
        return -TUSHI_EBADF;
    }
    if (st.is_dir) {
        fd_unpin(idx);
        return -TUSHI_EISDIR;
    }
    int64_t va = process_mmap(len, prot);
    if (va < 0) {
        fd_unpin(idx);
        return va;
    }
    /* Private copy: fill from the file, zero past EOF (the
     * anonymous pages are already zero). Writes never go back
     * to the file and MAP_SHARED is refused by the caller. The
     * pin is held across the fill (review M13 H1). */
    int rc = mmap_fill_file(t, (uint64_t)va, idx, offset, len);
    fd_unpin(idx);
    if (rc != 0) {
        process_munmap((uint64_t)va, len);
        return rc;
    }
    return va;
}

int process_fd_limit(task_t *t)
{
    if (!t || !t->is_user || !t->proc)
        return TASK_FD_MAX;
    uint64_t lim = ((process_t *)t->proc)->rlim[7][0];
    if (lim > TASK_FD_MAX)
        lim = TASK_FD_MAX;
    return (int)lim;
}

/* Linux mmap with MAP_FIXED / MAP_FIXED_NOREPLACE (M13): the
 * dynamic linker reserves a range with PROT_NONE, then maps
 * each PT_LOAD segment over it with MAP_FIXED. Fixed targets
 * are restricted to the mmap arena (declared: Linux allows
 * replacing any mapping in the own address space; replacing
 * stack/image/restorer here would break kernel invariants, so
 * those are EINVAL, never silently honoured). Existing pages
 * in the fixed range are unmapped and their frames freed
 * (shm/fb ranges refused like munmap). NOREPLACE fails EEXIST
 * if any page in range is already mapped, PROT_NONE
 * reservations included. */
int64_t process_mmap_linux(uint64_t addr, uint64_t len, uint64_t prot,
                           int fixed, int noreplace, int fd,
                           uint64_t offset)
{
    task_t *t = task_current();
    if (!t->is_user || len == 0)
        return -TUSHI_EINVAL;
    if (prot & ~(uint64_t)(TUSHI_PROT_READ | TUSHI_PROT_WRITE |
                           TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL;
    if ((prot & TUSHI_PROT_WRITE) && (prot & TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL; /* W^X */
    process_t *p = t->proc;
    if (len > p->rlim[9][0]) /* RLIMIT_AS, per-mapping declared */
        return -TUSHI_ENOMEM;
    if (!fixed && (!noreplace || addr == 0)) {
        /* Hint ignored (declared): bump-allocate in the arena.
         * MAP_FIXED_NOREPLACE with addr NULL is a plain mmap
         * on Linux. */
        int64_t va = fd >= 0 ? process_mmap_file(fd, offset, len,
                                                 prot)
                             : process_mmap(len, prot);
        return va;
    }
    /* Fixed target: mmap arena, or the brk growth window
     * (musl mallocng maps a PROT_NONE guard page there with
     * MAP_FIXED; a later brk growth into it fails cleanly
     * with the old break, like a collision on Linux). */
    int in_arena = addr >= MMAP_BASE && addr < MMAP_LIMIT &&
                   len <= MMAP_LIMIT - addr;
    int in_brk = p->brk_base && addr >= p->brk_base &&
                 addr < p->brk_base + 16ULL * 1024 * 1024 &&
                 len <= p->brk_base + 16ULL * 1024 * 1024 - addr;
    if ((addr & (PAGE - 1)) != 0 || (!in_arena && !in_brk))
        return -TUSHI_EINVAL;
    uint64_t span = align_up(len, PAGE);
    if (span > 64ULL * 1024 * 1024)
        return -TUSHI_EINVAL;
    /* Pin the file for the whole fixed mapping + fill: a
     * sibling close/reuse cannot alias it (review M13 H1). */
    int idx = -1;
    if (fd >= 0) {
        idx = fd_pin(t, fd, NULL);
        if (idx == FD_CLOSED || idx < 0) {
            if (idx != FD_CLOSED)
                fd_unpin(idx);
            return -TUSHI_EBADF;
        }
        tushi_stat_t st;
        if (vfs_fstat_idx(idx, &st) != 0) {
            fd_unpin(idx);
            return -TUSHI_EBADF;
        }
        if (st.is_dir) {
            fd_unpin(idx);
            return -TUSHI_EISDIR;
        }
    }
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va)
            continue;
        uint64_t s0 = p->shm_maps[i].va;
        uint64_t s1 = s0 + p->shm_maps[i].pages * PAGE;
        if (addr < s1 && s0 < addr + span) {
            if (idx >= 0)
                fd_unpin(idx);
            return -TUSHI_EINVAL;
        }
    }
    if (p->fb_va) {
        uint64_t s1 = p->fb_va + p->fb_pages * PAGE;
        if (addr < s1 && p->fb_va < addr + span) {
            if (idx >= 0)
                fd_unpin(idx);
            return -TUSHI_EINVAL;
        }
    }
    if (shared_overlaps(p, addr, addr + span)) {
        if (idx >= 0)
            fd_unpin(idx);
        return -TUSHI_EINVAL; /* MAP_FIXED over MAP_SHARED */
    }
    vmm_t v;
    proc_vmm(p, &v);
    if (noreplace) {
        for (uint64_t a = addr; a < addr + span; a += PAGE) {
            uint64_t pte = 0;
            if (vmm_walk_leaf(&v, a, &pte) == 0 &&
                (pte & VMM_USER)) {
                if (idx >= 0)
                    fd_unpin(idx);
                return -TUSHI_EEXIST;
            }
        }
    } else {
        /* MAP_FIXED: drop whatever was there first. */
        for (uint64_t a = addr; a < addr + span; a += PAGE) {
            uint64_t old = 0;
            if (vmm_unmap(&v, a, &old) == 0) {
                hal_invlpg(a);
                proc_untrack_free(p, old);
            }
        }
    }
    uint64_t flags = VMM_USER;
    if (prot != 0)
        flags |= VMM_PRESENT;
    if (prot & TUSHI_PROT_WRITE)
        flags |= VMM_WRITE;
    if (!(prot & TUSHI_PROT_EXEC))
        flags |= VMM_NX;
    uint64_t mapped = 0;
    int rc = map_user_range_n(p, &v, addr, span, flags, &mapped);
    if (rc != 0) {
        for (uint64_t a = addr; a < addr + mapped * PAGE;
             a += PAGE) {
            uint64_t old = 0;
            if (vmm_unmap(&v, a, &old) == 0) {
                hal_invlpg(a);
                proc_untrack_free(p, old);
            }
        }
        if (idx >= 0)
            fd_unpin(idx);
        return rc;
    }
    /* MAP_FIXED must not poison the bump hint (review M13 M3):
     * only a fixed mapping exactly at the hint advances it;
     * plain mmap hole-searches around fixed ranges. */
    if (addr == p->mmap_next)
        p->mmap_next = addr + span;
    if (idx >= 0) {
        rc = mmap_fill_file(t, addr, idx, offset, len);
        fd_unpin(idx);
        if (rc != 0) {
            process_munmap(addr, span);
            return rc;
        }
    }
    return (int64_t)addr;
}

/* ---------------- M16 MAP_SHARED file-backed ----------------
 * A small kernel page cache: one frame per (file, page index),
 * shared by every process mapping that page, so writes through
 * one mapping are visible through another (and to process-shared
 * futexes, keyed by frame). Frames are written back to the file
 * on msync/munmap/exec/exit, capped at the file's current size
 * (mapping past EOF reads zeros instead of SIGBUS, declared;
 * read()/write() are not coherent with dirty mapped pages until
 * writeback, declared). Identity is (path, inode) revalidated
 * through the pinned open file: a replaced file does not join
 * the old cache entry. */
#define SHARED_FILES_MAX 8
#define SHARED_PAGES_MAX 1024 /* 4 MiB of cache, declared */
#define SHARED_MAP_MAX (4ULL * 1024 * 1024)
typedef struct {
    int used;
    char path[128];
    uint64_t inode;
    int idx;  /* pinned open-file reference for load/writeback */
    int refs; /* live mappings */
} shared_file_t;
typedef struct {
    int used;
    shared_file_t *file;
    uint64_t page; /* file page index */
    uint64_t frame;
    int refs; /* live mappings covering this page */
} shared_page_t;
static shared_file_t g_shared_files[SHARED_FILES_MAX];
static shared_page_t g_shared_pages[SHARED_PAGES_MAX];
static mutex_t g_shared_mutex; /* zero-init = mutex_init */

static int shared_str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Caller holds g_shared_mutex. */
static void shared_writeback_page(shared_file_t *f, uint64_t page,
                                  uint64_t frame)
{
    tushi_stat_t st;
    if (vfs_fstat_idx(f->idx, &st) != 0)
        return;
    uint64_t start = page * PAGE;
    if (start >= st.size)
        return; /* never extend the file from a mapping */
    uint64_t n = st.size - start;
    if (n > PAGE)
        n = PAGE;
    (void)vfs_pwrite_idx(f->idx, phys_ptr(frame), n, start);
}

/* Caller holds g_shared_mutex. Find or create the cache file
 * for (path, inode); idx is a pinned open file of the caller
 * (a fresh reference is taken for a new entry). */
static shared_file_t *shared_file_get(const char *path,
                                      uint64_t inode, int idx)
{
    shared_file_t *slot = NULL;
    for (int i = 0; i < SHARED_FILES_MAX; i++) {
        shared_file_t *f = &g_shared_files[i];
        if (!f->used) {
            if (!slot)
                slot = f;
            continue;
        }
        if (f->inode == inode && shared_str_eq(f->path, path)) {
            char now[128];
            if (vfs_fd_path_any_idx(f->idx, now, sizeof(now)) == 0 &&
                shared_str_eq(now, path))
                return f;
            /* File replaced under the cache: do not join. The
             * old entry keeps its (now identity-broken) pinned
             * fd; its writeback fails EBADF inside the VFS. */
        }
    }
    if (!slot)
        return NULL;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    for (int i = 0; i < 127 && path[i]; i++)
        slot->path[i] = path[i];
    slot->inode = inode;
    slot->idx = idx;
    vfs_fd_ref(idx);
    return slot;
}

/* Caller holds g_shared_mutex. */
static shared_page_t *shared_page_get(shared_file_t *f,
                                      uint64_t page, int load_idx)
{
    shared_page_t *slot = NULL;
    for (int i = 0; i < SHARED_PAGES_MAX; i++) {
        shared_page_t *pg = &g_shared_pages[i];
        if (pg->used && pg->file == f && pg->page == page)
            return pg;
        if (!pg->used && !slot)
            slot = pg;
    }
    if (!slot)
        return NULL;
    uint64_t frame = frame_alloc_zero();
    if (!frame)
        return NULL;
    /* Load current file content (zero past EOF, declared). */
    uint8_t buf[4096];
    int64_t got = vfs_pread_idx(load_idx, buf, PAGE, page * PAGE);
    if (got > 0)
        memcpy(phys_ptr(frame), buf, (size_t)got);
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->file = f;
    slot->page = page;
    slot->frame = frame;
    return slot;
}

/* Drop one mapping record: writeback, unref pages/file.
 * Caller holds g_shared_mutex; PTEs already unmapped or about
 * to be discarded with the address space. */
static void shared_drop_record(process_t *p, int slot)
{
    shared_file_t *f = p->shared_maps[slot].file;
    if (!f)
        return;
    uint64_t first = p->shared_maps[slot].offset / PAGE;
    uint64_t pages = p->shared_maps[slot].pages;
    for (uint64_t i = 0; i < pages; i++) {
        for (int j = 0; j < SHARED_PAGES_MAX; j++) {
            shared_page_t *pg = &g_shared_pages[j];
            if (pg->used && pg->file == f &&
                pg->page == first + i) {
                shared_writeback_page(f, pg->page, pg->frame);
                if (--pg->refs <= 0) {
                    frame_free(pg->frame);
                    memset(pg, 0, sizeof(*pg));
                }
                break;
            }
        }
    }
    if (--f->refs <= 0) {
        vfs_fd_unref(f->idx);
        memset(f, 0, sizeof(*f));
    }
    memset(&p->shared_maps[slot], 0, sizeof(p->shared_maps[slot]));
}

/* Write back + drop every shared mapping of a dying/replaced
 * address space (exec commit, last-thread reap). */
static void shared_drop_all(process_t *p)
{
    mutex_lock(&g_shared_mutex);
    for (int i = 0; i < PROCESS_MAX_SHARED; i++)
        shared_drop_record(p, i);
    mutex_unlock(&g_shared_mutex);
}

static int process_munmap_shared(process_t *p, int slot)
{
    mutex_lock(&g_shared_mutex);
    uint64_t va = p->shared_maps[slot].va;
    uint64_t pages = p->shared_maps[slot].pages;
    vmm_t v;
    proc_vmm(p, &v);
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t old = 0;
        if (vmm_unmap(&v, va + i * PAGE, &old) == 0)
            hal_invlpg(va + i * PAGE);
    }
    shared_drop_record(p, slot); /* writeback + unref */
    mutex_unlock(&g_shared_mutex);
    return 0;
}

/* Fork: child maps the same cache frames at the same VAs
 * with the parent's PTE flags (M16). */
static int shared_fork_inherit(process_t *child, process_t *parent)
{
    mutex_lock(&g_shared_mutex);
    vmm_t pv, cv;
    proc_vmm(parent, &pv);
    proc_vmm(child, &cv);
    for (int i = 0; i < PROCESS_MAX_SHARED; i++) {
        if (!parent->shared_maps[i].file)
            continue;
        shared_file_t *f = parent->shared_maps[i].file;
        uint64_t va = parent->shared_maps[i].va;
        uint64_t pages = parent->shared_maps[i].pages;
        uint64_t first = parent->shared_maps[i].offset / PAGE;
        int slot = -1;
        for (int j = 0; j < PROCESS_MAX_SHARED; j++)
            if (!child->shared_maps[j].file)
                slot = j;
        if (slot < 0)
            goto fail;
        uint64_t done_pg = 0;
        for (uint64_t pg = 0; pg < pages; pg++) {
            uint64_t pte = 0;
            if (vmm_walk_leaf(&pv, va + pg * PAGE, &pte) != 0)
                goto fail;
            uint64_t flags = pte & (VMM_PRESENT | VMM_WRITE |
                                    VMM_USER | VMM_NX);
            shared_page_t *cp = NULL;
            for (int j = 0; j < SHARED_PAGES_MAX; j++)
                if (g_shared_pages[j].used &&
                    g_shared_pages[j].file == f &&
                    g_shared_pages[j].page == first + pg)
                    cp = &g_shared_pages[j];
            if (!cp || vmm_map(&cv, va + pg * PAGE, cp->frame,
                               flags) != 0) {
                /* Unref pages taken for this partial record. */
                for (uint64_t q = 0; q < done_pg; q++)
                    for (int j = 0; j < SHARED_PAGES_MAX; j++) {
                        shared_page_t *op = &g_shared_pages[j];
                        if (op->used && op->file == f &&
                            op->page == first + q &&
                            --op->refs <= 0) {
                            frame_free(op->frame);
                            memset(op, 0, sizeof(*op));
                        }
                    }
                goto fail;
            }
            cp->refs++;
            done_pg++;
        }
        f->refs++;
        child->shared_maps[slot] = parent->shared_maps[i];
    }
    mutex_unlock(&g_shared_mutex);
    return 0;
fail:
    /* Roll back records completed so far (PTEs die with the
     * child address space in proc_fail). */
    for (int i = 0; i < PROCESS_MAX_SHARED; i++)
        shared_drop_record(child, i);
    mutex_unlock(&g_shared_mutex);
    return -TUSHI_ENOMEM;
}

int64_t process_mmap_shared_file(int fd, uint64_t offset,
                                 uint64_t len, uint64_t prot)
{
    task_t *t = task_current();
    if (!t->is_user || len == 0 || len > SHARED_MAP_MAX ||
        (offset & (PAGE - 1)) != 0)
        return -TUSHI_EINVAL;
    if (prot & ~(uint64_t)(TUSHI_PROT_READ | TUSHI_PROT_WRITE |
                           TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL;
    if ((prot & TUSHI_PROT_WRITE) && (prot & TUSHI_PROT_EXEC))
        return -TUSHI_EINVAL; /* W^X */
    process_t *p = t->proc;
    if (len > p->rlim[9][0])
        return -TUSHI_ENOMEM; /* RLIMIT_AS, per-mapping */
    int idx = fd_pin(t, fd, NULL);
    if (idx == FD_CLOSED)
        return -TUSHI_EBADF;
    if (idx < 0) {
        fd_unpin(idx);
        return -TUSHI_ENODEV; /* console/pipe/socket: no shared */
    }
    tushi_stat_t st;
    char path[128];
    int info = vfs_fd_info_idx(idx);
    if (vfs_fstat_idx(idx, &st) != 0 || st.is_dir ||
        st.type != TUSHI_TYPE_REG ||
        vfs_fd_path_any_idx(idx, path, sizeof(path)) != 0) {
        fd_unpin(idx);
        return -TUSHI_ENODEV; /* regular files only, declared */
    }
    if ((prot & TUSHI_PROT_WRITE) && (info & 3) != 3) {
        /* Writeback + page load need a read/write fd; a
         * write-only shared mapping would zero-fill pages it
         * cannot load (declared EACCES, shm_open uses RDWR). */
        fd_unpin(idx);
        return -TUSHI_EACCES;
    }
    if ((prot & TUSHI_PROT_READ) && !(info & 1)) {
        fd_unpin(idx);
        return -TUSHI_EACCES;
    }
    uint64_t pages = (len + PAGE - 1) / PAGE;
    uint64_t va = arena_find_free(p, pages * PAGE);
    if (!va) {
        fd_unpin(idx);
        return -TUSHI_ENOMEM;
    }
    mutex_lock(&g_shared_mutex);
    int slot = -1;
    for (int i = 0; i < PROCESS_MAX_SHARED; i++)
        if (!p->shared_maps[i].file)
            slot = i;
    shared_file_t *f = slot >= 0
                           ? shared_file_get(path, st.inode, idx)
                           : NULL;
    if (!f) {
        mutex_unlock(&g_shared_mutex);
        fd_unpin(idx);
        return -TUSHI_ENOMEM;
    }
    uint64_t flags = VMM_PRESENT | VMM_USER;
    if (prot & TUSHI_PROT_WRITE)
        flags |= VMM_WRITE;
    if (!(prot & TUSHI_PROT_EXEC))
        flags |= VMM_NX;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t done = 0;
    int rc = 0;
    for (; done < pages; done++) {
        shared_page_t *pg =
            shared_page_get(f, offset / PAGE + done, idx);
        if (!pg || vmm_map(&v, va + done * PAGE, pg->frame,
                           flags) != 0) {
            rc = -TUSHI_ENOMEM;
            break;
        }
        pg->refs++;
        hal_invlpg(va + done * PAGE);
    }
    if (rc != 0) {
        /* Roll back the pages mapped by this call. */
        for (uint64_t i = 0; i < done; i++) {
            uint64_t old = 0;
            if (vmm_unmap(&v, va + i * PAGE, &old) == 0)
                hal_invlpg(va + i * PAGE);
            for (int j = 0; j < SHARED_PAGES_MAX; j++) {
                shared_page_t *pg = &g_shared_pages[j];
                if (pg->used && pg->file == f &&
                    pg->page == offset / PAGE + i &&
                    --pg->refs <= 0) {
                    frame_free(pg->frame);
                    memset(pg, 0, sizeof(*pg));
                }
            }
        }
        if (f->refs == 0) {
            vfs_fd_unref(f->idx);
            memset(f, 0, sizeof(*f));
        }
        mutex_unlock(&g_shared_mutex);
        fd_unpin(idx);
        return rc;
    }
    f->refs++;
    p->shared_maps[slot].file = f;
    p->shared_maps[slot].va = va;
    p->shared_maps[slot].offset = offset;
    p->shared_maps[slot].pages = pages;
    if (va + pages * PAGE > p->mmap_next)
        p->mmap_next = va + pages * PAGE;
    mutex_unlock(&g_shared_mutex);
    fd_unpin(idx);
    return (int64_t)va;
}

int process_msync(uint64_t addr, uint64_t len)
{
    task_t *t = task_current();
    if (!t->is_user || (addr & (PAGE - 1)) != 0)
        return -TUSHI_EINVAL;
    process_t *p = t->proc;
    uint64_t end = addr + len;
    if (end < addr)
        return -TUSHI_EINVAL;
    int any_mapped = 0;
    vmm_t v;
    proc_vmm(p, &v);
    for (uint64_t a = addr; a < end; a += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk_leaf(&v, a, &pte) == 0 && (pte & VMM_USER))
            any_mapped = 1;
    }
    if (len > 0 && !any_mapped)
        return -TUSHI_ENOMEM;
    mutex_lock(&g_shared_mutex);
    for (int i = 0; i < PROCESS_MAX_SHARED; i++) {
        if (!p->shared_maps[i].file)
            continue;
        shared_file_t *f = p->shared_maps[i].file;
        uint64_t s0 = p->shared_maps[i].va;
        uint64_t s1 = s0 + p->shared_maps[i].pages * PAGE;
        if (addr >= s1 || s0 >= end)
            continue;
        uint64_t first = p->shared_maps[i].offset / PAGE;
        for (uint64_t pg = 0; pg < p->shared_maps[i].pages;
             pg++) {
            uint64_t va = s0 + pg * PAGE;
            if (va < addr || va >= end)
                continue;
            for (int j = 0; j < SHARED_PAGES_MAX; j++) {
                shared_page_t *cp = &g_shared_pages[j];
                if (cp->used && cp->file == f &&
                    cp->page == first + pg)
                    shared_writeback_page(f, cp->page, cp->frame);
            }
        }
    }
    mutex_unlock(&g_shared_mutex);
    return 0;
}

/* 1 when [addr,end) overlaps a shared mapping of p. */
static int shared_overlaps(process_t *p, uint64_t addr, uint64_t end)
{
    for (int i = 0; i < PROCESS_MAX_SHARED; i++) {
        if (!p->shared_maps[i].file)
            continue;
        uint64_t s0 = p->shared_maps[i].va;
        uint64_t s1 = s0 + p->shared_maps[i].pages * PAGE;
        if (addr < s1 && s0 < end)
            return 1;
    }
    return 0;
}

int process_rw_other(task_t *t, uint64_t va, void *buf, uint64_t len,
                     int write)
{
    if (!t || !t->is_user || !t->proc)
        return -1;
    return proc_rw_bytes(t->proc, va, buf, len, write);
}

int process_rw_current(uint64_t va, void *buf, uint64_t len, int write)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t done = 0;
    while (done < len) {
        uint64_t cur = va + done;
        uint64_t pte = 0;
        if (vmm_walk(&v, cur, &pte, NULL) != 0 || !(pte & VMM_USER))
            return -TUSHI_EFAULT;
        if (write && !(pte & VMM_WRITE))
            return -TUSHI_EFAULT;
        uint64_t pa = (pte & VMM_ADDR_MASK) + (cur & (PAGE - 1));
        uint64_t chunk = PAGE - (cur & (PAGE - 1));
        if (chunk > len - done)
            chunk = len - done;
        if (write)
            memcpy(phys_ptr(pa), (const uint8_t *)buf + done,
                   (size_t)chunk);
        else
            memcpy((uint8_t *)buf + done, phys_ptr(pa), (size_t)chunk);
        done += chunk;
    }
    return 0;
}

uint64_t process_phys_of(process_t *p, uint64_t va)
{
    if (!p)
        return 0;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t pte = 0;
    if (vmm_walk(&v, va, &pte, NULL) != 0 ||
        !(pte & VMM_PRESENT) || !(pte & VMM_USER))
        return 0;
    return (pte & VMM_ADDR_MASK) + (va & (PAGE - 1));
}

uint64_t process_user_phys(uint64_t va)
{
    task_t *t = task_current();
    if (!t->is_user)
        return 0;
    return process_phys_of(t->proc, va);
}

/* ---------------- M12: madvise / mremap ---------------- */

int process_madvise(uint64_t addr, uint64_t len, uint64_t advice)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    /* Validate addr/len/advice for EVERY advice, advisory ones
     * included (review): unaligned addr, negative/huge len and
     * ranges outside user space are EINVAL, never a fake ok. */
    /* Known Linux advices (M13): 0..4, 8 FREE, 9 REMOVE,
     * 10..25 advisory. 5/6/7 and >25 are EINVAL like Linux. */
    if ((advice > 4 && advice < 8) || advice > 25)
        return -TUSHI_EINVAL;
    if ((addr & (PAGE - 1)) != 0 || (int64_t)len < 0)
        return -TUSHI_EINVAL;
    if (len > 0 && !tushi_user_range_ok(addr, len))
        return -TUSHI_EINVAL;
    if (advice == 9) /* MADV_REMOVE: punch-hole on files */
        return -TUSHI_ENOSYS;
    if (advice != 4 && advice != 8)
        return 0; /* advisory no-op on a validated range
                     (declared: page presence is not checked
                     for advisory advices). MADV_FREE (8) falls
                     through to the DONTNEED path: zeroing is
                     stronger than FREE requires, and musl
                     mallocng relies on it succeeding. */
    if (len == 0)
        return -TUSHI_EINVAL;
    if (addr < MMAP_BASE || addr >= MMAP_LIMIT ||
        len > MMAP_LIMIT - addr)
        return -TUSHI_EINVAL; /* arena only, declared */
    process_t *p = t->proc;
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va)
            continue;
        uint64_t s0 = p->shm_maps[i].va;
        uint64_t s1 = s0 + p->shm_maps[i].pages * PAGE;
        if (addr < s1 && s0 < addr + len)
            return -TUSHI_EINVAL;
    }
    if (shared_overlaps(p, addr, addr + len))
        return -TUSHI_EINVAL; /* DONTNEED would zero shared pages */
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t end = align_up(addr + len, PAGE);
    /* Validate first, then zero: DONTNEED on a private anonymous
     * range reads back as zeros. File-backed private copies in
     * the arena are also zeroed (declared: they are copies, the
     * file is untouched; Linux would re-read the file). */
    for (uint64_t a = addr; a < end; a += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk_leaf(&v, a, &pte) != 0 || !(pte & VMM_USER))
            return -TUSHI_ENOMEM;
    }
    for (uint64_t a = addr; a < end; a += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk_leaf(&v, a, &pte) == 0 && (pte & VMM_PRESENT))
            memset(phys_ptr(pte & VMM_ADDR_MASK), 0, (size_t)PAGE);
    }
    return 0;
}

/* Linux mincore (SWARM track C): glibc grep probes residency of
 * its mmap'ed input. Pages here are always committed present
 * when mapped with prot != 0; a PROT_NONE reservation is mapped
 * USER but non-present and honestly reports 0. An unmapped page
 * anywhere in the range fails the whole call with ENOMEM, like
 * Linux. vec is written in chunks; a sibling munmap racing the
 * walk can only turn a later page into ENOMEM, never corrupt. */
int process_mincore(uint64_t addr, uint64_t len, uint64_t vec)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if ((addr & (PAGE - 1)) != 0 || (int64_t)len < 0)
        return -TUSHI_EINVAL;
    if (len == 0)
        return 0;
    if (!tushi_user_range_ok(addr, len))
        return -TUSHI_ENOMEM;
    uint64_t pages = (len + PAGE - 1) / PAGE;
    if (!user_range_writable(vec, pages))
        return -TUSHI_EFAULT;
    process_t *p = t->proc;
    vmm_t v;
    proc_vmm(p, &v);
    uint8_t out[512];
    for (uint64_t base = 0; base < pages; base += sizeof(out)) {
        uint64_t n = pages - base;
        if (n > sizeof(out))
            n = sizeof(out);
        for (uint64_t i = 0; i < n; i++) {
            uint64_t pte = 0;
            if (vmm_walk_leaf(&v, addr + (base + i) * PAGE,
                              &pte) != 0 ||
                !(pte & VMM_USER))
                return -TUSHI_ENOMEM;
            out[i] = (pte & VMM_PRESENT) ? 1 : 0;
        }
        if (copy_to_user(vec + base, out, n) != 0)
            return -TUSHI_EFAULT;
    }
    return 0;
}

int64_t process_mremap(uint64_t addr, uint64_t old_len,
                       uint64_t new_len, uint64_t flags)
{
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (flags & ~1ULL) /* only MREMAP_MAYMOVE */
        return -TUSHI_EINVAL;
    if ((addr & (PAGE - 1)) != 0 || old_len == 0 || new_len == 0)
        return -TUSHI_EINVAL;
    if (addr < MMAP_BASE || addr >= MMAP_LIMIT ||
        old_len > MMAP_LIMIT - addr)
        return -TUSHI_EINVAL; /* arena only, declared */
    if (shared_overlaps(t->proc, addr, addr + old_len))
        return -TUSHI_EINVAL; /* shared mapping: no silent copy */
    uint64_t old_span = align_up(old_len, PAGE);
    uint64_t new_span = align_up(new_len, PAGE);
    if (new_span == old_span)
        return (int64_t)addr;
    if (new_span < old_span) {
        int rc = process_munmap(addr + new_span,
                                old_span - new_span);
        return rc == 0 ? (int64_t)addr : rc;
    }
    if (!(flags & 1))
        return -TUSHI_ENOMEM; /* grow without MAYMOVE */
    if (new_len > ((process_t *)t->proc)->rlim[9][0])
        return -TUSHI_ENOMEM; /* RLIMIT_AS (review M13 M1) */
    /* Derive prot from the first page. */
    process_t *p = t->proc;
    vmm_t v;
    proc_vmm(p, &v);
    uint64_t pte = 0;
    if (vmm_walk_leaf(&v, addr, &pte) != 0 || !(pte & VMM_USER))
        return -TUSHI_EFAULT;
    uint64_t prot = TUSHI_PROT_READ;
    if (pte & VMM_WRITE)
        prot |= TUSHI_PROT_WRITE;
    if (!(pte & VMM_NX))
        prot = TUSHI_PROT_READ | TUSHI_PROT_EXEC;
    int64_t nva = process_mmap(new_span, prot);
    if (nva < 0)
        return nva;
    uint8_t bounce[4096]; /* kernel stack: a static bounce was
                             shared unlocked across processes
                             under preemption (review H1) */
    uint64_t done = 0;
    while (done < old_len) {
        uint64_t chunk = old_len - done;
        if (chunk > sizeof(bounce))
            chunk = sizeof(bounce);
        if (proc_read_bytes(p, addr + done, bounce, chunk) != 0 ||
            proc_write_bytes(p, (uint64_t)nva + done, bounce,
                             chunk) != 0) {
            process_munmap((uint64_t)nva, new_span);
            return -TUSHI_EFAULT;
        }
        done += chunk;
    }
    process_munmap(addr, old_span);
    return nva;
}
