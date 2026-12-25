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
 *   - orphan reparented to pid 1           -> NOT a session
 *     leader (serviced must refuse it; regression for the
 *     fork+parent-death impersonation of the shell)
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


/* Orphan probe (review regression): permtest -> orphan-parent
 * (exits without waiting) -> orphan-child, which is reparented
 * to pid 1. The child must NOT carry SESSION_LEADER and, when
 * serviced is running, its "updater status" request must be
 * refused (reply 1), never executed as root. Result via file. */
static int orphan_child(void)
{
    sleep_ticks(30); /* parent exits, we are reparented */
    static tushi_proc_info_t procs[32];
    int64_t n = proc_list(procs, 32);
    int ok = 0, svc = -1;
    for (int64_t i = 0; i < n; i++) {
        if (procs[i].pid == getpid())
            ok = procs[i].parent_pid == 1 &&
                 (procs[i].flags &
                  TUSHI_PROC_FLAG_SESSION_LEADER) == 0;
        if (strcmp(procs[i].name, "serviced") == 0 &&
            procs[i].uid == 0)
            svc = (int)procs[i].pid;
    }
    if (ok && svc > 0) {
        const char *req = "updater status";
        if (ipc_trysend(svc, req, strlen(req) + 1) >= 0) {
            tushi_ipc_msg_t msg;
            int64_t sender = ipc_recv_timeout(&msg, 200);
            int32_t reply = 0;
            if (sender == svc && msg.len >= 4)
                memcpy(&reply, msg.data, 4);
            ok = sender == svc && reply == 1; /* refused */
        }
    }
    int64_t fd = open("/home/orphan-probe.result",
                      TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                          TUSHI_OPEN_WRITE_ONLY);
    if (fd >= 0) {
        write(fd, ok ? "ok\n" : "bad\n", ok ? 3 : 4);
        close(fd);
    }
    return ok ? 0 : 1;
}

static int orphan_parent(void)
{
    char *argv[3] = {(char *)"permtest", (char *)"orphan-child",
                     NULL};
    return spawn("/bin/permtest", argv) < 0 ? 1 : 0;
    /* exit without wait: the child becomes an orphan */
}

int main(int argc, char **argv, char **envp)
{
    (void)envp;
    if (argc > 1 && strcmp(argv[1], "orphan-parent") == 0)
        return orphan_parent();
    if (argc > 1 && strcmp(argv[1], "orphan-child") == 0)
        return orphan_child();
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

    /* Orphan impersonation probe (see orphan_child). */
    unlink("/home/orphan-probe.result");
    {
        char *pargv[3] = {(char *)"permtest",
                          (char *)"orphan-parent", NULL};
        int64_t pid = spawn("/bin/permtest", pargv);
        int32_t st = 1;
        expect("orphan-parent-spawn", pid > 0 &&
               wait(pid, &st) == 0 && st == 0);
        int got = 0;
        for (int i = 0; i < 50 && !got; i++) {
            int64_t rfd = open("/home/orphan-probe.result",
                               TUSHI_OPEN_READ_ONLY);
            if (rfd >= 0) {
                char buf[8] = {0};
                int64_t r = read(rfd, buf, sizeof(buf) - 1);
                close(rfd);
                got = r == 3 && strcmp(buf, "ok\n") == 0;
                if (r > 0 && !got)
                    break;
            }
            sleep_ticks(10);
        }
        expect("orphan-not-session-leader", got);
        unlink("/home/orphan-probe.result");
    }

    if (g_fail)
        return 1;
    printf("PERM-DENIED-OK\n");
    printf("SECURITY-USER-OK\n");
    return 0;
}
