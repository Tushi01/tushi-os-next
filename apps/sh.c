/* sh — native ring-3 shell (M5).
 *
 * Interactive mode: prompt "tushi> " on stdout, lines read byte by
 * byte from serial stdin (fd 0, blocking) with echo and basic
 * backspace handling; \r, \n and \r\n all terminate a line.
 * Commands: help, ls [path], cat <path>, echo <text...>,
 * run <path> [arg...] (spawn + wait, prints "[exit <code>]"),
 * exit [code]. A failing command prints "sh: ..." and the shell
 * continues; EOF on stdin exits 0.
 *
 * Selftest mode (argv[1] == "--selftest"): commands are read from
 * /etc/shell-script instead of stdin, with no prompt or echo. The
 * script written by tools/mkimage.c must succeed command by
 * command (`run` succeeds when spawn+wait succeed, whatever the
 * child's exit code); at the end (EOF or `exit`) it prints
 * SHELL-OK and exits 0, or SHELL-FAIL and exits 1 on the first
 * failing command. */
#include "tushi.h"

#define LINE_MAX 256
#define ARGS_MAX 8

/* ---- line input ---- */

typedef struct {
    int64_t fd;
    int echo;        /* interactive: echo received characters */
    int skip_lf;     /* swallow the \n of a \r\n pair */
    char buf[512];   /* buffered reads (script mode) */
    uint64_t pos, len;
} reader_t;

/* Next input byte, or -1 on EOF/error. Interactive mode reads one
 * byte at a time so echo is immediate; script mode buffers. */
static int reader_getc(reader_t *r)
{
    if (r->echo) {
        char c;
        return read(r->fd, &c, 1) == 1 ? (uint8_t)c : -1;
    }
    if (r->pos >= r->len) {
        int64_t n = read(r->fd, r->buf, sizeof(r->buf));
        if (n <= 0)
            return -1;
        r->pos = 0;
        r->len = (uint64_t)n;
    }
    return (uint8_t)r->buf[r->pos++];
}

/* Read one line into out (NUL-terminated, no terminator).
 * Returns 1 on a line, 0 on EOF with nothing read. */
static int read_line(reader_t *r, char *out, uint64_t cap)
{
    uint64_t n = 0;
    for (;;) {
        int c = reader_getc(r);
        if (c < 0)
            return n > 0; /* EOF: deliver a partial last line */
        if (r->skip_lf) {
            r->skip_lf = 0;
            if (c == '\n')
                continue; /* second half of \r\n: not a new line */
        }
        if (c == '\r' || c == '\n') {
            if (c == '\r')
                r->skip_lf = 1;
            if (r->echo)
                write(TUSHI_STDOUT, "\n", 1);
            out[n] = '\0';
            return 1;
        }
        if (c == 0x7f || c == 0x08) { /* DEL / BS */
            if (n > 0) {
                n--;
                if (r->echo)
                    write(TUSHI_STDOUT, "\b \b", 3);
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f)
            continue; /* ignore other control bytes */
        if (n + 1 < cap) {
            out[n++] = (char)c;
            if (r->echo) {
                char ch = (char)c;
                write(TUSHI_STDOUT, &ch, 1);
            }
        }
        /* Overlong lines are truncated, not echoed past the cap. */
    }
}

/* ---- commands ---- */

/* Split line in place into argv-style words. Returns word count. */
static int split(char *line, char **argv, int max)
{
    int argc = 0;
    char *p = line;
    while (*p && argc < max) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
    }
    return argc;
}

static int parse_int(const char *s, int *out)
{
    int sign = 1, v = 0, any = 0;
    if (*s == '-') {
        sign = -1;
        s++;
    }
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        if (v > 100000000)
            return 0; /* overflow guard */
        v = v * 10 + (*s - '0');
        any = 1;
    }
    if (!any)
        return 0;
    *out = sign * v;
    return 1;
}

static int cmd_help(void)
{
    printf("comandi: help | ls [path] | cat <path> | echo <testo> | "
           "touch <path> | run <path> [arg...] | hwinfo | "
           "admin installer|updater ... | id | exit [code]\n");
    return 0;
}

static int cmd_ls(const char *path)
{
    static char buf[4096];
    int64_t n = listdir(path, buf, sizeof(buf));
    if (n < 0) {
        printf("sh: ls %s: %s\n", path, tushi_errstr(n));
        return 1;
    }
    write(TUSHI_STDOUT, buf, (uint64_t)n); /* "name\n" / "name/\n" */
    return 0;
}

static int cmd_cat(const char *path)
{
    int64_t fd = open(path, TUSHI_OPEN_READ_ONLY);
    if (fd < 0) {
        printf("sh: cat %s: %s\n", path, tushi_errstr(fd));
        return 1;
    }
    char buf[512];
    int64_t n;
    int rc = 0;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        write(TUSHI_STDOUT, buf, (uint64_t)n);
    if (n < 0) {
        printf("sh: cat %s: %s\n", path, tushi_errstr(n));
        rc = 1;
    }
    close(fd);
    return rc;
}

static int cmd_run(int argc, char **argv)
{
    /* argv[0] = "run", argv[1] = path; child argv starts at path. */
    char *child_argv[ARGS_MAX];
    int n = 0;
    for (int i = 1; i < argc && n < ARGS_MAX - 1; i++)
        child_argv[n++] = argv[i];
    child_argv[n] = NULL;
    int64_t pid = spawn(argv[1], child_argv);
    if (pid < 0) {
        printf("sh: run %s: %s\n", argv[1], tushi_errstr(pid));
        return 1;
    }
    int32_t status = 0;
    int64_t rc = wait(pid, &status);
    if (rc < 0) {
        printf("sh: wait %s: %s\n", argv[1], tushi_errstr(rc));
        return 1;
    }
    printf("[exit %d]\n", (int)status);
    return 0; /* the child code is reported, not a shell failure */
}

/* admin: ask serviced (root service broker, M11) to run the
 * installer/updater. The shell itself is uid 1000 and cannot run
 * them directly (raw-disk syscalls need uid 0 / CAP_DISK). */
static int cmd_admin(int argc, char **argv)
{
    if (argc < 2) {
        printf("sh: admin installer|updater ...\n");
        return 1;
    }
    static tushi_proc_info_t procs[32];
    int64_t n = proc_list(procs, 32);
    int64_t svc = -1;
    for (int64_t i = 0; i < n; i++)
        if (strcmp(procs[i].name, "serviced") == 0 &&
            procs[i].uid == 0 && procs[i].parent_pid == 1 &&
            (procs[i].flags & TUSHI_PROC_FLAG_SESSION_LEADER))
            svc = procs[i].pid;
    if (svc < 0) {
        printf("sh: serviced non attivo\n");
        return 1;
    }
    char req[56];
    uint64_t pos = 0;
    for (int i = 1; i < argc; i++) {
        uint64_t w = strlen(argv[i]);
        if (pos + w + 2 > sizeof(req)) {
            printf("sh: admin: richiesta troppo lunga\n");
            return 1;
        }
        if (pos)
            req[pos++] = ' ';
        memcpy(req + pos, argv[i], w);
        pos += w;
    }
    req[pos] = 0;
    if (ipc_send(svc, req, pos + 1) < 0) {
        printf("sh: admin: invio fallito\n");
        return 1;
    }
    tushi_ipc_msg_t msg;
    if (ipc_recv(&msg) < 0 || msg.len < 4) {
        printf("sh: admin: nessuna risposta\n");
        return 1;
    }
    int32_t code;
    memcpy(&code, msg.data, 4);
    printf("[admin exit %d]\n", (int)code);
    return code == 0 ? 0 : 1;
}

static void print_hex4(uint32_t v)
{
    const char *hex = "0123456789abcdef";
    char buf[5];
    buf[0] = hex[(v >> 12) & 15];
    buf[1] = hex[(v >> 8) & 15];
    buf[2] = hex[(v >> 4) & 15];
    buf[3] = hex[v & 15];
    buf[4] = '\0';
    printf("%s", buf);
}

static int cmd_hwinfo(void)
{
    static tushi_hwinfo_t hw;
    if (hwinfo(&hw) < 0) {
        printf("sh: hwinfo non disponibile\n");
        return 1;
    }
    printf("CPU %s %s family=%d model=%d stepping=%d\n",
           hw.cpu_vendor, hw.cpu_brand, (int)hw.cpu_family,
           (int)hw.cpu_model, (int)hw.cpu_stepping);
    printf("core presenti=%d online=%d interrupt=%s ioapic=%d "
           "acpi_tabelle=%d\n",
           (int)hw.cpus_present, (int)hw.cpus_online,
           hw.apic_mode ? "APIC" : "PIC+PIT(fallback)",
           (int)hw.ioapic_count, (int)hw.acpi_tables);
    printf("RAM %d MiB libera %d MiB framebuffer %dx%d\n",
           (int)hw.ram_mib, (int)hw.free_mib, (int)hw.fb_width,
           (int)hw.fb_height);
    printf("PCI dispositivi=%d\n", (int)hw.pci_total);
    for (uint32_t i = 0; i < hw.pci_count; i++) {
        const tushi_hw_pci_t *d = &hw.pci[i];
        printf("  %d:%d.%d ", (int)d->bus, (int)d->dev, (int)d->fn);
        print_hex4(d->vendor);
        printf(":");
        print_hex4(d->device);
        printf(" classe=%d/%d/%d irq=%d driver=%s\n",
               (int)d->class_code, (int)d->subclass,
               (int)d->prog_if, (int)d->irq_line, d->driver);
    }
    printf("HWREPORT-OK\n");
    return 0;
}

/* Execute one parsed command. Returns 0 ok, 1 failed, or
 * 2 + (code & 0xff) for `exit [code]` (code in *exit_code). */
static int exec_cmd(int argc, char **argv, int *exit_code)
{
    if (argc == 0 || argv[0][0] == '#')
        return 0;
    if (strcmp(argv[0], "help") == 0)
        return cmd_help();
    if (strcmp(argv[0], "ls") == 0)
        return cmd_ls(argc > 1 ? argv[1] : "/");
    if (strcmp(argv[0], "cat") == 0) {
        if (argc < 2) {
            printf("sh: cat: manca il percorso\n");
            return 1;
        }
        return cmd_cat(argv[1]);
    }
    if (strcmp(argv[0], "echo") == 0) {
        for (int i = 1; i < argc; i++)
            printf("%s%s", i > 1 ? " " : "", argv[i]);
        printf("\n");
        return 0;
    }
    if (strcmp(argv[0], "run") == 0) {
        if (argc < 2) {
            printf("sh: run: manca il percorso\n");
            return 1;
        }
        return cmd_run(argc, argv);
    }
    if (strcmp(argv[0], "touch") == 0) {
        if (argc < 2) {
            printf("sh: touch: manca il percorso\n");
            return 1;
        }
        int64_t fd = open(argv[1], TUSHI_OPEN_CREATE |
                                       TUSHI_OPEN_WRITE_ONLY);
        if (fd < 0) {
            printf("sh: touch %s: %s\n", argv[1],
                   tushi_errstr(fd));
            return 1;
        }
        close(fd);
        return 0;
    }
    if (strcmp(argv[0], "hwinfo") == 0)
        return cmd_hwinfo();
    if (strcmp(argv[0], "admin") == 0)
        return cmd_admin(argc, argv);
    if (strcmp(argv[0], "id") == 0) {
        printf("uid=%d gid=%d caps=%d\n", (int)getuid(),
               (int)getgid(), (int)getcaps());
        return 0;
    }
    if (strcmp(argv[0], "exit") == 0) {
        int code = 0;
        if (argc > 1 && !parse_int(argv[1], &code)) {
            printf("sh: exit: codice non valido\n");
            return 1;
        }
        *exit_code = code;
        return 2;
    }
    printf("sh: comando sconosciuto: %s\n", argv[0]);
    return 1;
}

int main(int argc, char **argv, char **envp)
{
    (void)envp;
    int selftest = argc > 1 && strcmp(argv[1], "--selftest") == 0;
    reader_t r = {0};
    r.fd = TUSHI_STDIN;
    r.echo = !selftest;
    if (selftest) {
        r.fd = open("/etc/shell-script", TUSHI_OPEN_READ_ONLY);
        if (r.fd < 0) {
            printf("SHELL-FAIL\n");
            return 1;
        }
    }

    char line[LINE_MAX];
    for (;;) {
        if (!selftest)
            write(TUSHI_STDOUT, "tushi> ", 7);
        if (!read_line(&r, line, sizeof(line)))
            break; /* EOF */
        char *words[ARGS_MAX];
        int nwords = split(line, words, ARGS_MAX);
        int exit_code = 0;
        int rc = exec_cmd(nwords, words, &exit_code);
        if (rc == 2) { /* exit command */
            if (selftest) {
                printf("SHELL-OK\n");
                return 0;
            }
            return exit_code;
        }
        if (rc != 0 && selftest) {
            printf("SHELL-FAIL\n");
            return 1;
        }
    }
    if (selftest) {
        printf("SHELL-OK\n");
        return 0;
    }
    return 0;
}
