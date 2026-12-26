/* musl-tls (M17): TLS client with real certificate verification
 * using Mbed TLS 3.6.2 (pinned, Apache-2.0; see
 * tests/linux-compat/tls/fetch.sh and docs/THIRD-PARTY.md),
 * musl-static. The test CA is generated at build time
 * (build/m17-tls/ca.crt, embedded below); the harness peer
 * serves peer.test signed by that CA on 10.0.2.2:18083 and a
 * wrong-host (other.test) certificate on :18084. Verification
 * is MBEDTLS_SSL_VERIFY_REQUIRED with hostname checking and is
 * never disabled: the wrong-host handshake must fail. Exit 54. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "musl_common.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "psa/crypto.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

/* Generated at build time from build/m17-tls/ca.crt (PEM). */
#include "m17_tls_ca.h"

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    int n = send(fd, buf, len, MSG_NOSIGNAL);
    if (n < 0)
        return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE
                               : MBEDTLS_ERR_NET_SEND_FAILED;
    return n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    int n = recv(fd, buf, len, 0);
    if (n < 0)
        return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_READ
                               : MBEDTLS_ERR_NET_RECV_FAILED;
    if (n == 0)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    return n;
}

/* One TLS session to 10.0.2.2:port with SNI/hostname peer.test.
 * Returns 0 and fills version_out on a verified session that
 * exchanged ping/pong; negative mbedtls error otherwise. */
static int tls_session(int port, char *version_out, size_t vcap,
                       uint32_t *verify_flags)
{
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt ca;
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
    int fd = -1;
    int ret;

    if (psa_crypto_init() != PSA_SUCCESS)
        return -1;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&ca);
    mbedtls_ssl_config_init(&conf);
    mbedtls_ssl_init(&ssl);

    ret = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func,
                                &entropy,
                                (const unsigned char *)"musl-tls",
                                8);
    if (ret != 0)
        goto out;
    /* CA PEM must be NUL-terminated for the parser. */
    static unsigned char ca_pem[8192];
    if (m17_tls_ca_len >= sizeof(ca_pem)) {
        ret = -1;
        goto out;
    }
    memcpy(ca_pem, m17_tls_ca, m17_tls_ca_len);
    ca_pem[m17_tls_ca_len] = '\0';
    ret = mbedtls_x509_crt_parse(&ca, ca_pem, m17_tls_ca_len + 1);
    if (ret != 0)
        goto out;
    ret = mbedtls_ssl_config_defaults(
        &conf, MBEDTLS_SSL_IS_CLIENT,
        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0)
        goto out;
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &ca, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    ret = mbedtls_ssl_setup(&ssl, &conf);
    if (ret != 0)
        goto out;
    ret = mbedtls_ssl_set_hostname(&ssl, "peer.test");
    if (ret != 0)
        goto out;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        ret = -1;
        goto out;
    }
    struct timeval tv = {10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(0x0a000202u);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
        ret = -1;
        goto out;
    }
    mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);
    while ((ret = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ &&
            ret != MBEDTLS_ERR_SSL_WANT_WRITE)
            break;
    }
    if (verify_flags)
        *verify_flags = mbedtls_ssl_get_verify_result(&ssl);
    if (ret != 0)
        goto out;
    if (version_out && vcap) {
        const char *v = mbedtls_ssl_get_version(&ssl);
        size_t i = 0;
        while (v[i] && i + 1 < vcap) {
            version_out[i] = v[i];
            i++;
        }
        version_out[i] = '\0';
    }
    const char *ping = "TUSHI-TLS-PING";
    size_t off = 0;
    while (off < strlen(ping)) {
        ret = mbedtls_ssl_write(
            &ssl, (const unsigned char *)ping + off,
            strlen(ping) - off);
        if (ret == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (ret < 0)
            goto out;
        off += (size_t)ret;
    }
    unsigned char buf[64];
    size_t got = 0;
    while (got < 14) {
        ret = mbedtls_ssl_read(&ssl, buf + got, sizeof(buf) - got);
        if (ret == MBEDTLS_ERR_SSL_WANT_READ)
            continue;
        if (ret <= 0) {
            if (ret == 0)
                ret = MBEDTLS_ERR_SSL_CONN_EOF;
            goto out;
        }
        got += (size_t)ret;
    }
    ret = memcmp(buf, "TUSHI-TLS-PONG", 14) == 0 ? 0 : -2;
    if (ret == 0)
        (void)mbedtls_ssl_close_notify(&ssl);
out:
    if (fd >= 0)
        close(fd);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&ca);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    return ret;
}

int main(void)
{
    musl_app_name = "musl-tls";
    char version[32] = "";
    uint32_t flags = 0xFFFFFFFFu;
    int ret = tls_session(18083, version, sizeof(version), &flags);
    if (ret != 0) {
        char err[128];
        mbedtls_strerror(ret, err, sizeof(err));
        printf("MUSL-TLS-ERROR %d %s flags=%u\n", ret, err, flags);
        fflush(stdout);
    }
    CHECK(ret == 0, 1);
    CHECK(flags == 0, 2); /* chain + hostname verified */
    printf("MUSL-TLS-VERSION %s\n", version);
    CHECK(strstr(version, "TLS") != NULL, 3);
    printf("MUSL-TLS-OK\n");
    fflush(stdout);

    /* Wrong-host certificate (other.test, same CA): handshake
     * must be refused by verification, never accepted. */
    flags = 0;
    ret = tls_session(18084, NULL, 0, &flags);
    printf("MUSL-TLS-BADCERT ret=%d flags=%u\n", ret, flags);
    fflush(stdout);
    CHECK(ret != 0, 4);
    CHECK(flags != 0, 5);
    printf("MUSL-TLS-BADCERT-REJECTED\n");
    fflush(stdout);
    return 54;
}
