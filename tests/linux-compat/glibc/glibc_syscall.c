/* glibc-syscall: statfs/fstatfs, sendfile, sigaltstack and
 * the C.UTF-8 locale under real glibc. Exit 55.
 * These were the declared ENOSYS gaps of track C (sed-sys
 * probed statfs, grep-sys sigaltstack, sendfile unexercised);
 * now they are real syscalls with exact assertions:
 *  - statfs/fstatfs report the real TushiFS geometry
 *    (4096 block, data blocks, free blocks/inodes, namelen);
 *  - sendfile copies file->file (explicit offset semantics)
 *    and file->pipe, exact bytes, offsets asserted;
 *  - sigaltstack installs a real alternate stack and a
 *    SA_ONSTACK handler provably runs on it;
 *  - setlocale("C.UTF-8") succeeds from the real Ubuntu
 *    /usr/lib/locale/C.utf8 category files copied into the
 *    image at build time, and multibyte conversion
 *    round-trips. */
#define _GNU_SOURCE
#include "glibc_common.h"
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <locale.h>
#include <langinfo.h>
#include <wchar.h>
#include <wctype.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sendfile.h>
#include <stdint.h>

static volatile sig_atomic_t handler_ran;
static volatile sig_atomic_t handler_on_alt;

static char alt_stack_mem[65536];

static void usr1_handler(int sig)
{
    (void)sig;
    char local;
    uintptr_t p = (uintptr_t)&local;
    uintptr_t lo = (uintptr_t)alt_stack_mem;
    uintptr_t hi = lo + sizeof(alt_stack_mem);
    handler_on_alt = (p >= lo && p < hi) ? 1 : 0;
    handler_ran = 1;
}

int main(void)
{
    glibc_app_name = "glibc-syscall";

    /* --- statfs / fstatfs: real TushiFS geometry --- */
    struct statfs sf;
    CHECK(statfs("/", &sf) == 0, 1);
    CHECK(sf.f_bsize == 4096, 2);
    CHECK(sf.f_frsize == 4096, 3);
    CHECK(sf.f_blocks > 0, 4);
    CHECK(sf.f_bfree > 0 && sf.f_bfree < sf.f_blocks, 5);
    CHECK(sf.f_bavail == sf.f_bfree, 6);
    CHECK(sf.f_files > 0, 7);
    CHECK(sf.f_ffree > 0 && sf.f_ffree < sf.f_files, 8);
    CHECK(sf.f_namelen == 48, 9);
    CHECK(sf.f_type != 0, 10);
    printf("GLIBC-STATFS type=%lx bsize=%ld blocks=%ld free=%ld "
           "files=%ld ffree=%ld namelen=%ld\n",
           (unsigned long)sf.f_type, (long)sf.f_bsize,
           (long)sf.f_blocks, (long)sf.f_bfree, (long)sf.f_files,
           (long)sf.f_ffree, (long)sf.f_namelen);
    int dfd = open("/home", O_RDONLY);
    CHECK(dfd >= 0, 11);
    struct statfs sf2;
    CHECK(fstatfs(dfd, &sf2) == 0, 12);
    CHECK(sf2.f_blocks == sf.f_blocks && sf2.f_bsize == 4096, 13);
    CHECK(close(dfd) == 0, 14);
    CHECK(statfs("/no-such-path-tushi", &sf2) != 0 &&
          errno == ENOENT, 15);
    CHECK(fstatfs(-1, &sf2) != 0 && errno == EBADF, 16);

    /* --- sendfile file -> file, explicit offset --- */
    int in = open("/etc/motd", O_RDONLY);
    CHECK(in >= 0, 17);
    const char *dst = "/home/glibc-sendfile.txt";
    int out = open(dst, O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(out >= 0, 18);
    off_t off = 0;
    ssize_t sent = sendfile(out, in, &off, 4096);
    CHECK(sent == 27, 19); /* "Benvenuto su Tushi OS NEXT\n" */
    CHECK(off == 27, 20);
    CHECK(lseek(in, 0, SEEK_CUR) == 0, 21); /* in offset untouched */
    char buf[64] = {0};
    CHECK(pread(out, buf, sizeof(buf) - 1, 0) == 27, 22);
    CHECK(strcmp(buf, "Benvenuto su Tushi OS NEXT\n") == 0, 23);
    /* NULL offset: uses and advances the in-fd offset. */
    CHECK(lseek(in, 10, SEEK_SET) == 10, 24);
    CHECK(lseek(out, 0, SEEK_SET) == 0, 25);
    sent = sendfile(out, in, NULL, 5);
    CHECK(sent == 5, 26);
    CHECK(lseek(in, 0, SEEK_CUR) == 15, 27);
    memset(buf, 0, sizeof(buf));
    CHECK(pread(out, buf, 5, 0) == 5, 28);
    CHECK(memcmp(buf, "su Tu", 5) == 0, 29);
    /* EOF: zero bytes, not an error. */
    off = 27;
    CHECK(sendfile(out, in, &off, 16) == 0, 30);
    /* Bad in-fd kind (pipe as input) is EINVAL, like Linux. */
    int pfd[2];
    CHECK(pipe(pfd) == 0, 31);
    off = 0;
    CHECK(sendfile(out, pfd[0], &off, 1) < 0 && errno == EINVAL, 32);

    /* --- sendfile file -> pipe --- */
    off = 0;
    sent = sendfile(pfd[1], in, &off, 27);
    CHECK(sent == 27 && off == 27, 33);
    memset(buf, 0, sizeof(buf));
    CHECK(read(pfd[0], buf, 27) == 27, 34);
    CHECK(strcmp(buf, "Benvenuto su Tushi OS NEXT\n") == 0, 35);
    CHECK(close(pfd[0]) == 0 && close(pfd[1]) == 0, 36);
    CHECK(close(in) == 0 && close(out) == 0, 37);
    CHECK(unlink(dst) == 0, 38);

    /* --- sigaltstack: real alternate signal stack --- */
    stack_t oldss;
    memset(&oldss, 0, sizeof(oldss));
    CHECK(sigaltstack(NULL, &oldss) == 0, 39);
    CHECK(oldss.ss_flags & SS_DISABLE, 40);
    stack_t ss;
    ss.ss_sp = alt_stack_mem;
    ss.ss_size = sizeof(alt_stack_mem);
    ss.ss_flags = 0;
    CHECK(sigaltstack(&ss, NULL) == 0, 41);
    memset(&oldss, 0, sizeof(oldss));
    CHECK(sigaltstack(NULL, &oldss) == 0, 42);
    CHECK(oldss.ss_sp == alt_stack_mem, 43);
    CHECK(oldss.ss_size == sizeof(alt_stack_mem), 44);
    CHECK(!(oldss.ss_flags & SS_DISABLE), 45);
    /* Too small: ENOMEM. Bad flags: EINVAL. */
    stack_t small = { alt_stack_mem, 0, 512 };
    CHECK(sigaltstack(&small, NULL) != 0 && errno == ENOMEM, 46);
    stack_t badf = { alt_stack_mem, 0x4000, sizeof(alt_stack_mem) };
    CHECK(sigaltstack(&badf, NULL) != 0 && errno == EINVAL, 47);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = usr1_handler;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    CHECK(sigaction(SIGUSR1, &sa, NULL) == 0, 48);
    CHECK(raise(SIGUSR1) == 0, 49);
    CHECK(handler_ran == 1, 50);
    CHECK(handler_on_alt == 1, 51);
    /* Disable again; query reports SS_DISABLE. */
    stack_t dis = { NULL, SS_DISABLE, 0 };
    CHECK(sigaltstack(&dis, NULL) == 0, 52);
    memset(&oldss, 0, sizeof(oldss));
    CHECK(sigaltstack(NULL, &oldss) == 0, 53);
    CHECK(oldss.ss_flags & SS_DISABLE, 54);

    /* --- C.UTF-8 built-in locale (no archive in image) --- */
    const char *loc = setlocale(LC_ALL, "C.UTF-8");
    if (!loc)
        printf("GLIBC-LOCALE-ERR errno=%d\n", errno);
    CHECK(loc != NULL, 55);
    const char *codeset = nl_langinfo(CODESET);
    CHECK(codeset != NULL && strcmp(codeset, "UTF-8") == 0, 56);
    /* U+00E9 (e-acute) = 0xC3 0xA9 in UTF-8. */
    const char *eacute = "\xc3\xa9";
    wchar_t wc = 0;
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    size_t n = mbrtowc(&wc, eacute, 2, &st);
    CHECK(n == 2 && wc == 0xe9, 57);
    char mb[8] = {0};
    memset(&st, 0, sizeof(st));
    n = wcrtomb(mb, 0xe9, &st);
    CHECK(n == 2 && memcmp(mb, eacute, 2) == 0, 58);
    CHECK(towupper(0xe9) == 0xc9, 59);
    CHECK(mblen(eacute, 2) == 2, 60);
    printf("GLIBC-LOCALE %s codeset=%s\n", loc, codeset);

    printf("GLIBC-SYSCALL-OK\n");
    fflush(stdout);
    return 55;
}
