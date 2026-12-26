/* Tiny one-shot loopback HTTP server: test harness for the
 * real curl proof in tools-test.sh (SWARM2 track D). Not a
 * product server: binds 127.0.0.1:18080, writes the ready-file
 * named by argv[1] once listening, serves exactly one GET with
 * a fixed body, prints TOOLS-HTTPD-OK and exits 0. Any error
 * prints TOOLS-HTTPD-FAIL <what> and exits 1. Compiled static
 * with musl-gcc by the Makefile, like the other test apps. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const char body[] = "TOOLS-HTTP-BODY-42\n";

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("TOOLS-HTTPD-FAIL usage\n");
        return 1;
    }
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        printf("TOOLS-HTTPD-FAIL socket\n");
        return 1;
    }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(18080);
    addr.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 */
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(srv, 4) != 0) {
        printf("TOOLS-HTTPD-FAIL bind-listen\n");
        return 1;
    }
    FILE *ready = fopen(argv[1], "w");
    if (!ready) {
        printf("TOOLS-HTTPD-FAIL ready-file\n");
        return 1;
    }
    fputs("ready\n", ready);
    fclose(ready);

    int conn = accept(srv, NULL, NULL);
    if (conn < 0) {
        printf("TOOLS-HTTPD-FAIL accept\n");
        return 1;
    }
    char req[2048];
    size_t used = 0;
    while (used + 1 < sizeof(req)) {
        ssize_t n = read(conn, req + used, sizeof(req) - 1 - used);
        if (n <= 0)
            break;
        used += (size_t)n;
        req[used] = '\0';
        if (strstr(req, "\r\n\r\n"))
            break;
    }
    req[used] = '\0';
    if (strncmp(req, "GET /tools-proof ", 17) != 0) {
        printf("TOOLS-HTTPD-FAIL request [%.40s]\n", req);
        return 1;
    }
    char resp[512];
    int len = snprintf(resp, sizeof(resp),
                       "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Content-Length: %zu\r\n"
                       "Connection: close\r\n"
                       "\r\n"
                       "%s",
                       strlen(body), body);
    size_t sent = 0;
    while (sent < (size_t)len) {
        ssize_t n = write(conn, resp + sent, (size_t)len - sent);
        if (n <= 0) {
            printf("TOOLS-HTTPD-FAIL write\n");
            return 1;
        }
        sent += (size_t)n;
    }
    close(conn);
    close(srv);
    printf("TOOLS-HTTPD-OK\n");
    fflush(stdout);
    return 0;
}
