/* Tushi OS NEXT update package format v2 (M11, ADR-011).
 *
 * Fixed 256-byte header + payload (today: kernel.elf bytes).
 * All integers little-endian, parsed byte-wise.
 *
 *   offset size field
 *        0    4 magic           "TUPD"
 *        4    4 header_len      256
 *        8    4 format_version  2
 *       12    4 package_version monotonic; updater refuses <=
 *                                committed version (trial-boot
 *                                commit, docs/SECURITY.md)
 *       16    8 payload_len     > 0
 *       24   32 payload_sha256
 *       56   64 signature       Ed25519 over
 *                                "TUSHI-UPDATE-V2\0" ||
 *                                header-with-signature-zeroed ||
 *                                payload
 *      120   32 target          NUL-padded ASCII, advisory;
 *                                updater allowlists it
 *      152   32 key_id          NUL-padded ASCII signer key id;
 *                                must match the embedded key
 *      184    4 flags           0; nonzero rejected
 *      188    4 reserved        0; nonzero rejected
 *      192   64 kernel_sig      Ed25519 over
 *                                "TUSHI-KERNEL-V1\0" || payload;
 *                                updater writes it as KERNELB.SIG
 *                                and the bootloader verifies the
 *                                slot kernel against it at boot
 *
 * Total size is exactly header_len + payload_len.
 *
 * Legacy v1 packages (128-byte header, HMAC-SHA256 with a shared
 * secret) are REJECTED by the updater: symmetric authentication
 * with a key shipped on the device is not a signature (audit F2).
 * update_pkg_is_legacy() exists only so the rejection is explicit
 * and testable. The embedded public key is a published TEST key
 * until production provisioning (crypto/update_key.h).
 */
#ifndef TUSHI_KERNEL_UPDATE_PKG_H
#define TUSHI_KERNEL_UPDATE_PKG_H

#include <stdint.h>
#include <stddef.h>
#include "sha256.h"
#include "ed25519.h"

#define UPDATE_PKG_HEADER_LEN     256u
#define UPDATE_PKG_FORMAT_VERSION 2u
#define UPDATE_PKG_TARGET_MAX     32u
#define UPDATE_PKG_KEY_ID_MAX     32u
#define UPDATE_PKG_DOMAIN         "TUSHI-UPDATE-V2"
#define UPDATE_PKG_DOMAIN_LEN     16u /* including the NUL */
#define KERNEL_SIG_DOMAIN         "TUSHI-KERNEL-V1"
#define KERNEL_SIG_DOMAIN_LEN     16u /* including the NUL */

#define UPDATE_PKG_OFF_HEADER_LEN      4u
#define UPDATE_PKG_OFF_FORMAT_VERSION  8u
#define UPDATE_PKG_OFF_PACKAGE_VERSION 12u
#define UPDATE_PKG_OFF_PAYLOAD_LEN     16u
#define UPDATE_PKG_OFF_PAYLOAD_SHA256  24u
#define UPDATE_PKG_OFF_SIGNATURE       56u
#define UPDATE_PKG_OFF_TARGET          120u
#define UPDATE_PKG_OFF_KEY_ID          152u
#define UPDATE_PKG_OFF_FLAGS           184u
#define UPDATE_PKG_OFF_RESERVED        188u
#define UPDATE_PKG_OFF_KERNEL_SIG      192u

#define UPDATE_PKG_OK            0
#define UPDATE_PKG_ERR_INVAL    (-1)
#define UPDATE_PKG_ERR_MAGIC    (-2)
#define UPDATE_PKG_ERR_VERSION  (-3)
#define UPDATE_PKG_ERR_SIZE     (-4)
#define UPDATE_PKG_ERR_TARGET   (-5)
#define UPDATE_PKG_ERR_DIGEST   (-6)
#define UPDATE_PKG_ERR_SIGNATURE (-7)
#define UPDATE_PKG_ERR_KEY_ID   (-8)
#define UPDATE_PKG_ERR_LEGACY   (-9) /* v1 HMAC package: refused */

typedef struct update_pkg_header {
    uint32_t format_version;
    uint32_t package_version;
    uint64_t payload_len;
    uint8_t payload_sha256[SHA256_DIGEST_SIZE];
    uint8_t signature[ED25519_SIG_SIZE];
    uint8_t kernel_sig[ED25519_SIG_SIZE];
    char target[UPDATE_PKG_TARGET_MAX];
    char key_id[UPDATE_PKG_KEY_ID_MAX];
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

static inline int update_pkg_is_legacy(const uint8_t *buf,
                                       uint64_t buf_len)
{
    return buf != NULL && buf_len >= 128 &&
           buf[0] == 'T' && buf[1] == 'U' && buf[2] == 'P' &&
           buf[3] == 'D' &&
           update_pkg_rd32(buf + UPDATE_PKG_OFF_FORMAT_VERSION) == 1;
}

static inline int update_pkg_parse_field(const uint8_t *src, char *dst,
                                         uint32_t max)
{
    int seen_nul = 0;
    for (uint32_t i = 0; i < max; i++) {
        uint8_t c = src[i];
        if (seen_nul) {
            if (c != 0)
                return -1;
            dst[i] = 0;
        } else if (c == 0) {
            seen_nul = 1;
            dst[i] = 0;
        } else if (c < 0x21u || c > 0x7eu) {
            return -1;
        } else {
            dst[i] = (char)c;
        }
    }
    return seen_nul ? 0 : -1;
}

static inline int update_pkg_parse(const uint8_t *buf, uint64_t buf_len,
                                   update_pkg_header_t *out)
{
    if (buf == NULL || out == NULL || buf_len < 12)
        return UPDATE_PKG_ERR_INVAL;
    if (buf[0] != 'T' || buf[1] != 'U' || buf[2] != 'P' ||
        buf[3] != 'D')
        return UPDATE_PKG_ERR_MAGIC;
    if (update_pkg_rd32(buf + UPDATE_PKG_OFF_FORMAT_VERSION) == 1)
        return UPDATE_PKG_ERR_LEGACY;
    if (buf_len < UPDATE_PKG_HEADER_LEN)
        return UPDATE_PKG_ERR_INVAL;
    if (update_pkg_rd32(buf + UPDATE_PKG_OFF_HEADER_LEN) !=
            UPDATE_PKG_HEADER_LEN ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_FORMAT_VERSION) !=
            UPDATE_PKG_FORMAT_VERSION ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_FLAGS) != 0 ||
        update_pkg_rd32(buf + UPDATE_PKG_OFF_RESERVED) != 0)
        return UPDATE_PKG_ERR_VERSION;
    out->format_version = UPDATE_PKG_FORMAT_VERSION;
    out->package_version =
        update_pkg_rd32(buf + UPDATE_PKG_OFF_PACKAGE_VERSION);
    out->payload_len = update_pkg_rd64(buf + UPDATE_PKG_OFF_PAYLOAD_LEN);
    if (out->payload_len == 0)
        return UPDATE_PKG_ERR_SIZE;
    for (uint32_t i = 0; i < SHA256_DIGEST_SIZE; i++)
        out->payload_sha256[i] = buf[UPDATE_PKG_OFF_PAYLOAD_SHA256 + i];
    for (uint32_t i = 0; i < ED25519_SIG_SIZE; i++) {
        out->signature[i] = buf[UPDATE_PKG_OFF_SIGNATURE + i];
        out->kernel_sig[i] = buf[UPDATE_PKG_OFF_KERNEL_SIG + i];
    }
    if (update_pkg_parse_field(buf + UPDATE_PKG_OFF_TARGET,
                               out->target, UPDATE_PKG_TARGET_MAX) != 0 ||
        out->target[0] != '/' || out->target[1] == 0)
        return UPDATE_PKG_ERR_TARGET;
    if (update_pkg_parse_field(buf + UPDATE_PKG_OFF_KEY_ID,
                               out->key_id, UPDATE_PKG_KEY_ID_MAX) != 0 ||
        out->key_id[0] == 0)
        return UPDATE_PKG_ERR_KEY_ID;
    out->flags = 0;
    return UPDATE_PKG_OK;
}

static inline int update_pkg_ct_equal(const uint8_t *a, const uint8_t *b,
                                      uint32_t len)
{
    uint8_t diff = 0;
    for (uint32_t i = 0; i < len; i++)
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    return diff == 0;
}

static inline int update_pkg_str_equal(const char *a, const char *b)
{
    uint32_t i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i])
            return 0;
        i++;
    }
    return a[i] == b[i];
}

/* Verify a whole package: structure, exact size, key id, payload
 * SHA-256, package Ed25519 signature and the detached kernel
 * signature. Nothing may be written to a slot before this passes. */
static inline int update_pkg_verify(const uint8_t *pkg, uint64_t pkg_len,
                                    const uint8_t pubkey[32],
                                    const char *expected_key_id,
                                    update_pkg_header_t *out)
{
    update_pkg_header_t hdr;
    if (pubkey == NULL || expected_key_id == NULL)
        return UPDATE_PKG_ERR_INVAL;
    int rc = update_pkg_parse(pkg, pkg_len, &hdr);
    if (rc != UPDATE_PKG_OK)
        return rc;
    /* Review: payload_len near 2^64 wraps the sum back to a small
     * pkg_len; bound it before any digest/signature reads. */
    if (hdr.payload_len > pkg_len - UPDATE_PKG_HEADER_LEN ||
        pkg_len != UPDATE_PKG_HEADER_LEN + hdr.payload_len)
        return UPDATE_PKG_ERR_SIZE;
    if (!update_pkg_str_equal(hdr.key_id, expected_key_id))
        return UPDATE_PKG_ERR_KEY_ID;
    const uint8_t *payload = pkg + UPDATE_PKG_HEADER_LEN;
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_oneshot(payload, hdr.payload_len, digest);
    if (!update_pkg_ct_equal(digest, hdr.payload_sha256,
                             SHA256_DIGEST_SIZE))
        return UPDATE_PKG_ERR_DIGEST;
    uint8_t zeroed[UPDATE_PKG_HEADER_LEN];
    for (uint32_t i = 0; i < UPDATE_PKG_HEADER_LEN; i++)
        zeroed[i] = pkg[i];
    for (uint32_t i = 0; i < ED25519_SIG_SIZE; i++)
        zeroed[UPDATE_PKG_OFF_SIGNATURE + i] = 0;
    static const char domain[UPDATE_PKG_DOMAIN_LEN] = UPDATE_PKG_DOMAIN;
    ed25519_part_t parts[3] = {
        {(const uint8_t *)domain, UPDATE_PKG_DOMAIN_LEN},
        {zeroed, UPDATE_PKG_HEADER_LEN},
        {payload, hdr.payload_len},
    };
    if (ed25519_verify_parts(pubkey, hdr.signature, parts, 3) != 0)
        return UPDATE_PKG_ERR_SIGNATURE;
    static const char kdomain[KERNEL_SIG_DOMAIN_LEN] =
        KERNEL_SIG_DOMAIN;
    ed25519_part_t kparts[2] = {
        {(const uint8_t *)kdomain, KERNEL_SIG_DOMAIN_LEN},
        {payload, hdr.payload_len},
    };
    if (ed25519_verify_parts(pubkey, hdr.kernel_sig, kparts, 2) != 0)
        return UPDATE_PKG_ERR_SIGNATURE;
    if (out != NULL)
        *out = hdr;
    return UPDATE_PKG_OK;
}

/* Verify a detached kernel signature (bootloader slot check). */
static inline int kernel_sig_verify(const uint8_t pubkey[32],
                                    const uint8_t sig[64],
                                    const uint8_t *kernel,
                                    uint64_t kernel_len)
{
    static const char kdomain[KERNEL_SIG_DOMAIN_LEN] =
        KERNEL_SIG_DOMAIN;
    ed25519_part_t parts[2] = {
        {(const uint8_t *)kdomain, KERNEL_SIG_DOMAIN_LEN},
        {kernel, kernel_len},
    };
    return ed25519_verify_parts(pubkey, sig, parts, 2);
}

#endif
