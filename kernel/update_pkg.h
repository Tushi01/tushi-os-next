/* Tushi OS NEXT update package format v1 (shared kernel/host contract).
 *
 * A package is a fixed 128-byte header followed by the opaque payload
 * (today: the raw bytes of the file to install, e.g. kernel.elf).
 * All integers are little-endian. The header is parsed byte-wise, so
 * no alignment or packed-struct assumptions are made anywhere.
 *
 *   offset size field
 *        0    4 magic          "TUPD"
 *        4    4 header_len     128 (bytes before the payload)
 *        8    4 format_version 1
 *       12    4 package_version  monotonic release number chosen by
 *                                the packager; the updater MUST refuse
 *                                a version <= the installed one unless
 *                                the user explicitly forces a downgrade
 *       16    8 payload_len    payload size in bytes (> 0)
 *       24   32 payload_sha256 SHA-256 of the payload alone
 *       56   32 hmac_sha256    HMAC-SHA256(key, header_with_this_field
 *                               _zeroed || payload)
 *       88   32 target         NUL-padded ASCII ESP path the payload
 *                                installs to, e.g. "/KERNEL.ELF".
 *                                Advisory only: the updater MUST check
 *                                it against its own allowlist and never
 *                                write to an arbitrary path from here.
 *      120    4 flags          0 in v1; nonzero must be rejected
 *      124    4 reserved       0; nonzero must be rejected
 *
 * Total file size is exactly header_len + payload_len; trailing bytes
 * must be rejected. The HMAC key is a shared secret provisioned out of
 * band (host side: tools/update_pkg.py --key-file hex). This is
 * symmetric authentication, NOT a public-key signature: anyone holding
 * the key can forge packages, so the key embedded in an updater image
 * is only as safe as that image. It detects corruption and casual
 * tampering; it is not a substitute for Secure Boot signing.
 *
 * Verification order for an updater: parse header, check exact size,
 * check target allowlist and package_version policy, verify payload
 * SHA-256, verify HMAC (constant-time compare), only then write the
 * payload anywhere. Keep the previous kernel (e.g. /KERNOLD.ELF) until
 * the new one has booted successfully.
 */
#ifndef TUSHI_KERNEL_UPDATE_PKG_H
#define TUSHI_KERNEL_UPDATE_PKG_H

#include <stdint.h>
#include <stddef.h>
#include "sha256.h"

#define UPDATE_PKG_MAGIC0 'T'
#define UPDATE_PKG_MAGIC1 'U'
#define UPDATE_PKG_MAGIC2 'P'
#define UPDATE_PKG_MAGIC3 'D'
#define UPDATE_PKG_HEADER_LEN    128u
#define UPDATE_PKG_FORMAT_VERSION 1u
#define UPDATE_PKG_TARGET_MAX     32u /* including the NUL pad */

/* Field offsets, for byte-wise access. */
#define UPDATE_PKG_OFF_HEADER_LEN      4u
#define UPDATE_PKG_OFF_FORMAT_VERSION  8u
#define UPDATE_PKG_OFF_PACKAGE_VERSION 12u
#define UPDATE_PKG_OFF_PAYLOAD_LEN     16u
#define UPDATE_PKG_OFF_PAYLOAD_SHA256  24u
#define UPDATE_PKG_OFF_HMAC            56u
#define UPDATE_PKG_OFF_TARGET          88u
#define UPDATE_PKG_OFF_FLAGS           120u
#define UPDATE_PKG_OFF_RESERVED        124u

#define UPDATE_PKG_OK            0
#define UPDATE_PKG_ERR_INVAL    (-1) /* NULL / buffer shorter than header */
#define UPDATE_PKG_ERR_MAGIC    (-2)
#define UPDATE_PKG_ERR_VERSION  (-3) /* format_version / header_len / flags */
#define UPDATE_PKG_ERR_SIZE     (-4) /* payload_len vs actual size */
#define UPDATE_PKG_ERR_TARGET   (-5) /* target not printable ASCII path */
#define UPDATE_PKG_ERR_DIGEST   (-6) /* payload SHA-256 mismatch */
#define UPDATE_PKG_ERR_HMAC     (-7) /* HMAC mismatch */

typedef struct update_pkg_header {
    uint32_t format_version;
    uint32_t package_version;
    uint64_t payload_len;
    uint8_t payload_sha256[SHA256_DIGEST_SIZE];
    uint8_t hmac_sha256[SHA256_DIGEST_SIZE];
    char target[UPDATE_PKG_TARGET_MAX]; /* NUL-terminated */
    uint32_t flags;
} update_pkg_header_t;

static inline uint32_t update_pkg_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t update_pkg_rd64(const uint8_t *p)
{
    return (uint64_t)update_pkg_rd32(p) |
           ((uint64_t)update_pkg_rd32(p + 4) << 32);
}

/* Parse and validate the 128-byte header at `buf` (buf_len >= 128).
 * Does NOT verify payload digest/HMAC (see update_pkg_verify) and does
 * NOT enforce target allowlist or version policy (updater's job). */
static inline int update_pkg_parse(const uint8_t *buf, uint64_t buf_len,
                                   update_pkg_header_t *out)
{
    uint32_t i;
    int seen_nul = 0;

    if (buf == NULL || out == NULL || buf_len < UPDATE_PKG_HEADER_LEN)
        return UPDATE_PKG_ERR_INVAL;
    if (buf[0] != UPDATE_PKG_MAGIC0 || buf[1] != UPDATE_PKG_MAGIC1 ||
        buf[2] != UPDATE_PKG_MAGIC2 || buf[3] != UPDATE_PKG_MAGIC3)
        return UPDATE_PKG_ERR_MAGIC;
    if (update_pkg_rd32(buf + UPDATE_PKG_OFF_HEADER_LEN) !=
            UPDATE_PKG_HEADER_LEN ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_FORMAT_VERSION) !=
            UPDATE_PKG_FORMAT_VERSION ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_FLAGS) != 0 ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_RESERVED) != 0)
        return UPDATE_PKG_ERR_VERSION;

    out->format_version = UPDATE_PKG_FORMAT_VERSION;
    out->package_version = update_pkg_rd32(buf + UPDATE_PKG_OFF_PACKAGE_VERSION);
    out->payload_len = update_pkg_rd64(buf + UPDATE_PKG_OFF_PAYLOAD_LEN);
    if (out->payload_len == 0)
        return UPDATE_PKG_ERR_SIZE;
    for (i = 0; i < SHA256_DIGEST_SIZE; i++) {
        out->payload_sha256[i] = buf[UPDATE_PKG_OFF_PAYLOAD_SHA256 + i];
        out->hmac_sha256[i] = buf[UPDATE_PKG_OFF_HMAC + i];
    }
    out->flags = 0;
    for (i = 0; i < UPDATE_PKG_TARGET_MAX; i++) {
        uint8_t c = buf[UPDATE_PKG_OFF_TARGET + i];
        if (seen_nul) {
            if (c != 0)
                return UPDATE_PKG_ERR_TARGET; /* garbage after NUL pad */
            out->target[i] = 0;
        } else if (c == 0) {
            seen_nul = 1;
            out->target[i] = 0;
        } else if (c < 0x21u || c > 0x7eu) {
            return UPDATE_PKG_ERR_TARGET; /* printable, no spaces */
        } else {
            out->target[i] = (char)c;
        }
    }
    if (out->target[0] != '/' || out->target[1] == 0)
        return UPDATE_PKG_ERR_TARGET;
    return UPDATE_PKG_OK;
}

/* Constant-time equality for digests/MACs. */
static inline int update_pkg_ct_equal(const uint8_t *a, const uint8_t *b,
                                      uint32_t len)
{
    uint8_t diff = 0;
    uint32_t i;
    for (i = 0; i < len; i++)
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    return diff == 0;
}

/* Verify a whole package held in memory: header, exact size, payload
 * SHA-256 and HMAC. For streaming verification use update_pkg_parse
 * plus sha256/hmac_sha256 streaming over header-with-zeroed-HMAC-field
 * followed by the payload, in that order. */
static inline int update_pkg_verify(const uint8_t *pkg, uint64_t pkg_len,
                                    const void *key, uint64_t key_len,
                                    update_pkg_header_t *out)
{
    update_pkg_header_t hdr;
    uint8_t digest[SHA256_DIGEST_SIZE];
    uint8_t zeroed[UPDATE_PKG_HEADER_LEN];
    hmac_sha256_ctx_t hctx;
    uint32_t i;
    int rc;

    if (key == NULL || key_len == 0)
        return UPDATE_PKG_ERR_INVAL;
    rc = update_pkg_parse(pkg, pkg_len, &hdr);
    if (rc != UPDATE_PKG_OK)
        return rc;
    if (pkg_len != UPDATE_PKG_HEADER_LEN + hdr.payload_len)
        return UPDATE_PKG_ERR_SIZE;

    sha256_oneshot(pkg + UPDATE_PKG_HEADER_LEN, hdr.payload_len, digest);
    if (!update_pkg_ct_equal(digest, hdr.payload_sha256,
                             SHA256_DIGEST_SIZE))
        return UPDATE_PKG_ERR_DIGEST;

    for (i = 0; i < UPDATE_PKG_HEADER_LEN; i++)
        zeroed[i] = pkg[i];
    for (i = 0; i < SHA256_DIGEST_SIZE; i++)
        zeroed[UPDATE_PKG_OFF_HMAC + i] = 0;
    hmac_sha256_init(&hctx, key, key_len);
    hmac_sha256_update(&hctx, zeroed, UPDATE_PKG_HEADER_LEN);
    hmac_sha256_update(&hctx, pkg + UPDATE_PKG_HEADER_LEN,
                       hdr.payload_len);
    hmac_sha256_final(&hctx, digest);
    if (!update_pkg_ct_equal(digest, hdr.hmac_sha256, SHA256_DIGEST_SIZE))
        return UPDATE_PKG_ERR_HMAC;

    if (out != NULL)
        *out = hdr;
    return UPDATE_PKG_OK;
}

#endif /* TUSHI_KERNEL_UPDATE_PKG_H */
