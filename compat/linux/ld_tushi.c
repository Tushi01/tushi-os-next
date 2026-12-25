/* ld-tushi.so.1: minimal dynamic linker for Tushi OS NEXT.
 *
 * Loads the DT_NEEDED shared libraries of a PT_INTERP program
 * from /lib, applies RELATIVE / GLOB_DAT / JUMP_SLOT / 64 /
 * COPY relocations eagerly (no lazy PLT, declared), then jumps
 * to the program entry with the original stack untouched.
 * Symbol lookup is a linear dynsym scan across the loaded
 * objects (main first, then libraries in load order).
 * No TLS, no IFUNC, no dlopen: those fail loudly with LD-FAIL.
 * This is our own linker; musl/glibc are NOT TESTED. */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

static i64 sys6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f)
{
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
    i64 ret;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}
#define SYS_write 1
#define SYS_openat 257
#define SYS_close 3
#define SYS_fstat 5
#define SYS_mmap 9
#define SYS_mprotect 10
#define SYS_exit_group 231

__attribute__((noreturn)) static void ld_fail(void)
{
    sys6(SYS_write, 1, (i64)"LD-FAIL\n", 8, 0, 0, 0);
    sys6(SYS_exit_group, 127, 0, 0, 0, 0, 0);
    for (;;) __asm__ volatile("hlt");
}

void *memcpy(void *dst, const void *src, u64 n)
{
    u8 *d = dst; const u8 *s = src;
    for (u64 i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
void *memset(void *dst, int v, u64 n)
{
    u8 *d = dst;
    for (u64 i = 0; i < n; i++) d[i] = (u8)v;
    return dst;
}
static int streq(const char *a, const char *b)
{
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

struct elf_phdr {
    u32 type, flags;
    u64 offset, vaddr, paddr, filesz, memsz, align;
};
struct elf_dyn { i64 tag; u64 val; };
struct elf_sym {
    u32 name; u8 info, other; u16 shndx; u64 value, size;
};
struct elf_rela { u64 offset; u64 info; i64 addend; };

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define DT_NULL 0
#define DT_NEEDED 1
#define DT_PLTRELSZ 2
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_STRSZ 10
#define DT_RELAENT 9
#define DT_JMPREL 23
#define AT_PHDR 3
#define AT_PHNUM 5
#define AT_ENTRY 9
#define AT_BASE 7

#define MAX_OBJECTS 8
struct object {
    u64 base;
    struct elf_dyn *dyn;
    struct elf_sym *symtab;
    const char *strtab;
    u32 nsyms;
    char name[32];
    struct { u64 vaddr, memsz; u32 flags; } loads[8];
    int nloads;
};
static struct object g_objs[MAX_OBJECTS];
static int g_nobjs;

static u64 dyn_get(struct object *o, i64 tag)
{
    for (struct elf_dyn *d = o->dyn; d->tag != DT_NULL; d++)
        if (d->tag == tag)
            return d->val;
    return 0;
}

static void object_init_dyn(struct object *o)
{
    u64 symtab = dyn_get(o, DT_SYMTAB);
    u64 strtab = dyn_get(o, DT_STRTAB);
    u64 hash = dyn_get(o, DT_HASH);
    o->symtab = symtab ? (struct elf_sym *)(o->base + symtab) : 0;
    o->strtab = strtab ? (const char *)(o->base + strtab) : 0;
    o->nsyms = 0;
    if (hash) {
        /* SysV hash: nbucket, nchain (= symbol count). */
        u32 *h = (u32 *)(o->base + hash);
        o->nsyms = h[1];
    }
}

/* Find a defined symbol across all objects. Returns address. */
static u64 lookup(const char *name, struct object *skip_copy_from)
{
    for (int i = 0; i < g_nobjs; i++) {
        struct object *o = &g_objs[i];
        if (o == skip_copy_from || !o->symtab)
            continue;
        for (u32 s = 0; s < o->nsyms; s++) {
            struct elf_sym *sym = &o->symtab[s];
            if (sym->shndx == 0 || sym->name == 0)
                continue;
            if (streq(o->strtab + sym->name, name))
                return o->base + sym->value;
        }
    }
    return 0;
}

static void apply_relocs(struct object *o, u64 rela_va, u64 relasz)
{
    if (!rela_va || !relasz)
        return;
    struct elf_rela *rela = (struct elf_rela *)(o->base + rela_va);
    u64 count = relasz / sizeof(struct elf_rela);
    for (u64 i = 0; i < count; i++) {
        u64 type = rela[i].info & 0xffffffffULL;
        u32 sym_idx = (u32)(rela[i].info >> 32);
        u64 *slot = (u64 *)(o->base + rela[i].offset);
        u64 sym_addr = 0;
        const char *sym_name = 0;
        if (sym_idx) {
            if (!o->symtab || sym_idx >= o->nsyms)
                ld_fail();
            struct elf_sym *sym = &o->symtab[sym_idx];
            sym_name = o->strtab + sym->name;
            if (sym->shndx != 0)
                sym_addr = o->base + sym->value;
            else
                sym_addr = lookup(sym_name,
                                  type == 5 ? o : (struct object *)0);
            if (!sym_addr && (sym->info >> 4) != 2 /* not weak */ &&
                type != 5)
                ld_fail();
        }
        switch (type) {
        case 8: /* R_X86_64_RELATIVE */
            *slot = o->base + (u64)rela[i].addend;
            break;
        case 6: /* GLOB_DAT */
        case 7: /* JUMP_SLOT (eager, declared) */
            *slot = sym_addr;
            break;
        case 1: /* R_X86_64_64 */
            *slot = sym_addr + (u64)rela[i].addend;
            break;
        case 5: { /* COPY: copy initial value from the library */
            if (!sym_addr)
                ld_fail();
            struct elf_sym *sym = &o->symtab[sym_idx];
            memcpy(slot, (void *)sym_addr, sym->size);
            break;
        }
        default: /* IRELATIVE/TLS/etc: honest failure */
            ld_fail();
        }
    }
}

static struct object *load_library(const char *name)
{
    for (int i = 0; i < g_nobjs; i++)
        if (streq(g_objs[i].name, name))
            return &g_objs[i];
    if (g_nobjs >= MAX_OBJECTS)
        ld_fail();
    char path[48] = "/lib/";
    int j = 5;
    for (int i = 0; name[i] && j < 47; i++) {
        if (name[i] == '/')
            ld_fail();
        path[j++] = name[i];
    }
    path[j] = 0;
    i64 fd = sys6(SYS_openat, -100, (i64)path, 0, 0, 0, 0);
    if (fd < 0)
        ld_fail();
    u8 statbuf[144];
    if (sys6(SYS_fstat, fd, (i64)statbuf, 0, 0, 0, 0) != 0)
        ld_fail();
    u64 fsize = *(u64 *)(statbuf + 48);
    /* Read the whole file into a scratch mapping to parse it. */
    i64 scratch = sys6(SYS_mmap, 0, (fsize + 4095) & ~4095ULL,
                       1 | 2, 0x02 | 0x20, -1, 0);
    if (scratch < 0 && scratch > -4096)
        ld_fail();
    u8 *buf = (u8 *)scratch;
    u64 done = 0;
    while (done < fsize) {
        i64 r = sys6(0, fd, (i64)(buf + done), (i64)(fsize - done),
                     0, 0, 0);
        if (r <= 0)
            ld_fail();
        done += (u64)r;
    }
    /* ELF header + program headers. */
    if (buf[0] != 0x7f || buf[1] != 'E' || buf[4] != 2)
        ld_fail();
    u64 phoff = *(u64 *)(buf + 32);
    u16 phentsize = *(u16 *)(buf + 54);
    u16 phnum = *(u16 *)(buf + 56);
    struct elf_phdr *ph = (struct elf_phdr *)(buf + phoff);
    (void)phentsize;
    u64 span = 0, dyn_vaddr = 0;
    for (int i = 0; i < phnum; i++) {
        if (ph[i].type == PT_LOAD) {
            u64 end = ph[i].vaddr + ph[i].memsz;
            if (end > span) span = end;
        }
        if (ph[i].type == PT_DYNAMIC)
            dyn_vaddr = ph[i].vaddr;
    }
    if (!span || !dyn_vaddr)
        ld_fail();
    span = (span + 4095) & ~4095ULL;
    i64 base = sys6(SYS_mmap, 0, (i64)span, 1 | 2, 0x02 | 0x20, -1, 0);
    if (base < 0 && base > -4096)
        ld_fail();
    for (int i = 0; i < phnum; i++) {
        if (ph[i].type != PT_LOAD)
            continue;
        memcpy((u8 *)base + ph[i].vaddr, buf + ph[i].offset,
               ph[i].filesz);
    }
    sys6(SYS_close, fd, 0, 0, 0, 0, 0);
    struct object *o = &g_objs[g_nobjs++];
    o->base = (u64)base;
    o->dyn = (struct elf_dyn *)((u64)base + dyn_vaddr);
    int k = 0;
    while (name[k] && k < 31) { o->name[k] = name[k]; k++; }
    o->name[k] = 0;
    object_init_dyn(o);
    for (int i = 0; i < phnum && o->nloads < 8; i++) {
        if (ph[i].type != PT_LOAD)
            continue;
        o->loads[o->nloads].vaddr = ph[i].vaddr;
        o->loads[o->nloads].memsz = ph[i].memsz;
        o->loads[o->nloads].flags = ph[i].flags;
        o->nloads++;
    }
    /* Dependencies first. Segment protections are applied by
     * ld_main after relocations (GOT/.data.rel.ro must stay
     * writable until then). */
    for (struct elf_dyn *d = o->dyn; d->tag != DT_NULL; d++)
        if (d->tag == DT_NEEDED)
            load_library(o->strtab + d->val);
    return o;
}

extern char _DYNAMIC[];

/* Returns the program entry address; the asm stub jumps there
 * with the original stack. */
u64 ld_main(u64 *stack)
{
    u64 argc = stack[0];
    u64 *auxv = stack + 1 + argc + 1;
    while (*auxv)
        auxv += 2;
    auxv += 2; /* skip envp NULL: auxv starts after it */
    /* Walk back: auxv computed above overshoots; recompute. */
    u64 *p = stack + 1 + argc + 1;
    while (*p)
        p++;
    auxv = p + 1;
    u64 phdr_va = 0, phnum = 0, entry = 0, interp_base = 0;
    for (u64 *a = auxv; a[0]; a += 2) {
        if (a[0] == AT_PHDR) phdr_va = a[1];
        if (a[0] == AT_PHNUM) phnum = a[1];
        if (a[0] == AT_ENTRY) entry = a[1];
        if (a[0] == AT_BASE) interp_base = a[1];
    }
    if (!phdr_va || !entry || !interp_base)
        ld_fail();
    /* Self-relocate RELATIVE entries before touching globals:
     * _DYNAMIC is reached PC-relative; its DT_RELA value is a
     * link-time vaddr, so add our load base. */
    struct elf_dyn *self_dyn;
    /* lea, not the GOT: the GOT slot itself needs relocation. */
    __asm__ volatile("lea _DYNAMIC(%%rip), %0" : "=r"(self_dyn));
    u64 self_rela = 0, self_relasz = 0;
    for (struct elf_dyn *d = self_dyn; d->tag != DT_NULL; d++) {
        if (d->tag == DT_RELA) self_rela = d->val;
        if (d->tag == DT_RELASZ) self_relasz = d->val;
    }
    if (self_rela) {
        struct elf_rela *rela =
            (struct elf_rela *)(interp_base + self_rela);
        for (u64 i = 0; i < self_relasz / sizeof(struct elf_rela); i++)
            if ((rela[i].info & 0xffffffffULL) == 8)
                *(u64 *)(interp_base + rela[i].offset) =
                    interp_base + (u64)rela[i].addend;
    }
    /* Main program object: load bias from PT_PHDR/PT_LOAD. */
    struct elf_phdr *ph = (struct elf_phdr *)phdr_va;
    u64 bias = 0, dyn_vaddr = 0;
    int bias_found = 0;
    for (u64 i = 0; i < phnum; i++) {
        if (ph[i].type == 6 /* PT_PHDR */) {
            bias = phdr_va - ph[i].vaddr;
            bias_found = 1;
        }
        if (ph[i].type == PT_DYNAMIC)
            dyn_vaddr = ph[i].vaddr;
    }
    if (!bias_found) {
        /* phdr sits in the first PT_LOAD at its file offset. */
        for (u64 i = 0; i < phnum; i++) {
            if (ph[i].type == PT_LOAD && ph[i].offset <= 0x1000) {
                bias = phdr_va - (ph[i].vaddr +
                                  (0x40 - ph[i].offset));
                bias_found = 1;
                break;
            }
        }
    }
    if (!bias_found || !dyn_vaddr)
        ld_fail();
    struct object *main_obj = &g_objs[g_nobjs++];
    main_obj->base = bias;
    main_obj->dyn = (struct elf_dyn *)(bias + dyn_vaddr);
    main_obj->name[0] = 0;
    object_init_dyn(main_obj);
    for (struct elf_dyn *d = main_obj->dyn; d->tag != DT_NULL; d++)
        if (d->tag == DT_NEEDED)
            load_library(main_obj->strtab + d->val);
    /* Relocate libraries first, then the main program. */
    for (int i = 1; i < g_nobjs; i++) {
        apply_relocs(&g_objs[i], dyn_get(&g_objs[i], DT_RELA),
                     dyn_get(&g_objs[i], DT_RELASZ));
        apply_relocs(&g_objs[i], dyn_get(&g_objs[i], DT_JMPREL),
                     dyn_get(&g_objs[i], DT_PLTRELSZ));
    }
    apply_relocs(main_obj, dyn_get(main_obj, DT_RELA),
                 dyn_get(main_obj, DT_RELASZ));
    apply_relocs(main_obj, dyn_get(main_obj, DT_JMPREL),
                 dyn_get(main_obj, DT_PLTRELSZ));
    /* W^X segment protections for libraries, after relocs. */
    for (int i = 1; i < g_nobjs; i++) {
        struct object *o = &g_objs[i];
        for (int k = 0; k < o->nloads; k++) {
            u64 start = (o->base + o->loads[k].vaddr) & ~4095ULL;
            u64 end = (o->base + o->loads[k].vaddr +
                       o->loads[k].memsz + 4095) & ~4095ULL;
            i64 prot = 0;
            if (o->loads[k].flags & 4) prot |= 1;
            if (o->loads[k].flags & 2) prot |= 2;
            if (o->loads[k].flags & 1) prot |= 4;
            if ((prot & 6) == 6)
                prot &= ~2; /* never W+X: drop write */
            if (end > start &&
                sys6(SYS_mprotect, (i64)start, (i64)(end - start),
                     prot, 0, 0, 0) != 0)
                ld_fail();
        }
    }
    sys6(SYS_write, 1, (i64)"LD-TUSHI-OK\n", 12, 0, 0, 0);
    return entry;
}

__asm__(
    ".globl _start\n"
    "_start:\n"
    "  mov %rsp, %rdi\n"
    "  call ld_main\n"
    "  jmp *%rax\n");
