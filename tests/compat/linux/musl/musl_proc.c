/* musl-proc: static musl fork/execve/pipe/posix_spawn. Exit 35. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <spawn.h>
#include <sys/wait.h>
#include <errno.h>

extern char **environ;

int main(void)
{
    musl_app_name = "musl-proc";
    /* fork + waitpid exit code */
    pid_t pid = fork();
    CHECK(pid >= 0, 1);
    if (pid == 0)
        _exit(17);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid, 2);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 17, 3);
    /* fork + execve of another musl app (exit 31) */
    pid = fork();
    CHECK(pid >= 0, 4);
    if (pid == 0) {
        char *args[] = {"musl-hello", NULL};
        execve("/bin/musl-hello", args, environ);
        _exit(98);
    }
    CHECK(waitpid(pid, &status, 0) == pid, 5);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 31, 6);
    /* pipe + dup2: child stdout into pipe, parent reads */
    int fds[2];
    CHECK(pipe(fds) == 0, 7);
    pid = fork();
    CHECK(pid >= 0, 8);
    if (pid == 0) {
        close(fds[0]);
        if (dup2(fds[1], 1) < 0)
            _exit(97);
        close(fds[1]);
        printf("pipe-musl-ok\n");
        fflush(stdout);
        _exit(0);
    }
    close(fds[1]);
    char buf[64] = {0};
    ssize_t got = read(fds[0], buf, sizeof(buf) - 1);
    close(fds[0]);
    CHECK(got == 13 && strcmp(buf, "pipe-musl-ok\n") == 0, 9);
    CHECK(waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 0, 10);
    /* posix_spawn (clone CLONE_VM|CLONE_VFORK shape in musl) */
    pid_t spid;
    char *sargs[] = {"musl-hello", NULL};
    int rc = posix_spawn(&spid, "/bin/musl-hello", NULL, NULL,
                         sargs, environ);
    CHECK(rc == 0, 11);
    CHECK(waitpid(spid, &status, 0) == spid, 12);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 31, 13);
    /* execve missing file: ENOENT, image intact */
    pid = fork();
    CHECK(pid >= 0, 14);
    if (pid == 0) {
        char *args[] = {"nope", NULL};
        execve("/bin/no-such-musl-app", args, environ);
        _exit(errno == ENOENT ? 23 : 96);
    }
    CHECK(waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 23, 15);
    printf("MUSL-PROC-OK\n");
    return 35;
}
