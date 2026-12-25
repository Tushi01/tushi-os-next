/* serviced — declared root service broker (M11, ADR-010).
 *
 * Init spawns this process as uid 0 with CAP_DISK. It is the ONLY
 * path by which a user session runs the installer/updater: the
 * shell/desktop (uid 1000, spawned directly by init) send an IPC
 * request naming an allowlisted service; serviced validates the
 * sender (must be an init-spawned session leader: the kernel
 * SESSION_LEADER flag, set only for processes init spawned
 * directly, plus uid 1000 — parent_pid alone is NOT proof, since
 * orphans are reparented to pid 1 and any app could fork, let the
 * parent die and impersonate the shell), validates arguments, then
 * spawns the service as root with CAP_DISK and replies with its
 * exit code. No other program can be requested, and arguments are
 * checked token by token: this is a fixed menu, not a root shell.
 *
 * Request format (IPC payload, NUL-terminated string):
 *   "installer <disk> --yes [username] [--with-test-update-fixtures]"
 *   "updater apply /update/<pkg>.tupd" | "updater rollback" |
 *   "updater status"
 * Reply: 4-byte exit code (little-endian) in the IPC payload.
 */
#include "tushi.h"

#define REQ_MAX 56

static int token_ok_installer(int argc, char **argv)
{
    if (argc < 3 || argc > 5)
        return 0;
    if (argv[1][0] < '0' || argv[1][0] > '9' || argv[1][1] != 0)
        return 0;
    if (strcmp(argv[2], "--yes") != 0)
        return 0;
    if (argc >= 4) {
        /* username, same rule as the installer itself */
        uint64_t n = strlen(argv[3]);
        if (n < 1 || n > 32 || argv[3][0] < 'a' || argv[3][0] > 'z')
            return 0;
        for (uint64_t i = 1; i < n; i++) {
            char c = argv[3][i];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '_' || c == '-'))
                return 0;
        }
    }
    if (argc == 5 &&
        strcmp(argv[4], "--with-test-update-fixtures") != 0)
        return 0;
    return 1;
}

static int token_ok_updater(int argc, char **argv)
{
    if (argc == 2)
        return strcmp(argv[1], "rollback") == 0 ||
               strcmp(argv[1], "status") == 0;
    if (argc == 3 && strcmp(argv[1], "apply") == 0) {
        const char *p = argv[2];
        if (strncmp(p, "/update/", 8) != 0)
            return 0;
        uint64_t n = strlen(p);
        if (n <= 8 || n > 40)
            return 0;
        for (uint64_t i = 8; i < n; i++) {
            char c = p[i];
            if (c == '/' || c == '\\')
                return 0;
            if (c == '.' && p[i + 1] == '.')
                return 0;
        }
        return strcmp(p + n - 5, ".tupd") == 0;
    }
    return 0;
}

static int sender_is_session_leader(int64_t pid)
{
    static tushi_proc_info_t procs[32];
    int64_t n = proc_list(procs, 32);
    for (int64_t i = 0; i < n; i++) {
        if (procs[i].pid == pid)
            return procs[i].parent_pid == 1 && procs[i].uid == 1000 &&
                   (procs[i].flags &
                    TUSHI_PROC_FLAG_SESSION_LEADER) != 0;
    }
    return 0;
}

int main(void)
{
    printf("SERVICED-READY uid=%d caps=%d\n", (int)getuid(),
           (int)getcaps());
    for (;;) {
        tushi_ipc_msg_t msg;
        int64_t sender = ipc_recv(&msg);
        if (sender < 0)
            continue;
        int32_t reply = 1;
        char req[REQ_MAX + 1];
        uint64_t len = msg.len < REQ_MAX ? msg.len : REQ_MAX;
        memcpy(req, msg.data, len);
        req[len] = 0;
        if (!sender_is_session_leader(sender)) {
            printf("SERVICED-REJECT sender=%d not session leader\n",
                   (int)sender);
            ipc_trysend(sender, &reply, sizeof(reply));
            continue;
        }
        char *argv[8];
        int argc = 0;
        char *p = req;
        while (*p && argc < 7) {
            while (*p == ' ')
                p++;
            if (!*p)
                break;
            argv[argc++] = p;
            while (*p && *p != ' ')
                p++;
            if (*p)
                *p++ = 0;
        }
        argv[argc] = NULL;
        const char *path = NULL;
        if (argc >= 1 && strcmp(argv[0], "installer") == 0 &&
            token_ok_installer(argc, argv))
            path = "/bin/installer";
        else if (argc >= 1 && strcmp(argv[0], "updater") == 0 &&
                 token_ok_updater(argc, argv))
            path = "/bin/updater";
        if (!path) {
            printf("SERVICED-REJECT bad request\n");
            ipc_trysend(sender, &reply, sizeof(reply));
            continue;
        }
        printf("SERVICED-RUN %s\n", path);
        int64_t pid = spawn_ex(path, argv, 0, 0, TUSHI_CAP_DISK);
        if (pid < 0) {
            printf("SERVICED-FAIL spawn rc=%d\n", (int)pid);
            ipc_trysend(sender, &reply, sizeof(reply));
            continue;
        }
        int32_t status = 1;
        if (wait(pid, &status) == 0)
            reply = status;
        printf("SERVICED-DONE %s exit=%d\n", path, (int)reply);
        ipc_trysend(sender, &reply, sizeof(reply));
    }
    return 0;
}
