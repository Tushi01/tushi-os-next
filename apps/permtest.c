/* permtest — multiuser/capability enforcement check (M5, M11).
 *
 * Spawned as uid/gid 1000 with no capabilities (kernel self-test
 * on live/test images, or `run /bin/permtest` from the shell).
 * Every privileged operation must be refused and ordinary user
 * file access in /home must work:
 *   - /etc/secret (root, 0600) open        -> EACCES
 *   - create /etc/permtest-evil            -> EACCES
 *   - create/write/unlink /home file       -> ok
 *   - disk_info / disk_read / disk_write   -> EPERM (no CAP_DISK)
 *   - fb_claim / input_read                -> EPERM/EACCES
 *     (no CAP_DISPLAY; name is irrelevant since M11)
 *   - net_ping                             -> EPERM (no CAP_NET_RAW)
 *   - setuid(0) / setgid(0)                -> EPERM
 *   - spawn_ex as uid 0 / with CAP_DISK    -> EPERM
 * Prints PERM-DENIED-OK (M5 marker) and SECURITY-USER-OK (M11)
 * and exits 0 only if every check holds. */
#include "tushi.h"

static int g_fail;

static void expect(const char *name, int cond)
{
    if (!cond) {
        printf("PERM-FAIL %s\n", name);
        g_fail = 1;
    }
}

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    expect("uid1000", getuid() == 1000);
    expect("gid1000", getgid() == 1000);
    expect("caps0", getcaps() == 0);

    int64_t fd = open("/etc/secret", TUSHI_OPEN_READ_ONLY);
    expect("secret-denied", fd == -TUSHI_EACCES);
    if (fd >= 0)
        close(fd);

    fd = open("/etc/permtest-evil",
              TUSHI_OPEN_CREATE | TUSHI_OPEN_WRITE_ONLY);
    expect("etc-write-denied", fd == -TUSHI_EACCES);
    if (fd >= 0)
        close(fd);

    fd = open("/home/permtest.tmp",
              TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                  TUSHI_OPEN_WRITE_ONLY);
    expect("home-write-ok", fd >= 0);
    if (fd >= 0) {
        expect("home-write-bytes", write(fd, "ok\n", 3) == 3);
        close(fd);
        expect("home-unlink-ok", unlink("/home/permtest.tmp") == 0);
    }

    tushi_disk_info_t dinfo;
    expect("disk-info-denied", disk_info(0, &dinfo) == -TUSHI_EPERM);
    static uint8_t sector[512];
    expect("disk-read-denied",
           disk_read(0, 0, sector, 1) == -TUSHI_EPERM);
    expect("disk-write-denied",
           disk_write(0, 0, sector, 1) == -TUSHI_EPERM);

    tushi_fb_info_t fb;
    expect("fb-claim-denied", fb_claim(&fb) == -TUSHI_EPERM);
    tushi_input_event_t ev;
    expect("input-denied", input_read(&ev, 0) == -TUSHI_EACCES);
    expect("net-ping-denied", net_ping(0x0A000202u) == -TUSHI_EPERM);

    expect("setuid-denied", setuid(0) == -TUSHI_EPERM);
    expect("setgid-denied", setgid(0) == -TUSHI_EPERM);
    expect("still-uid1000", getuid() == 1000);

    char *child_argv[2] = {(char *)"hello", NULL};
    expect("spawn-root-denied",
           spawn_ex("/bin/hello", child_argv, 0, 0, 0) ==
               -TUSHI_EPERM);
    expect("spawn-cap-denied",
           spawn_ex("/bin/hello", child_argv, 1000, 1000,
                    TUSHI_CAP_DISK) == -TUSHI_EPERM);
    expect("spawn-display-cap-denied",
           spawn_ex("/bin/desktop", child_argv, 1000, 1000,
                    TUSHI_CAP_DISPLAY) == -TUSHI_EPERM);

    if (g_fail)
        return 1;
    printf("PERM-DENIED-OK\n");
    printf("SECURITY-USER-OK\n");
    return 0;
}
