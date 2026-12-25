/* Ed25519 signature VERIFICATION (RFC 8032), freestanding.
 *
 * Written for Tushi OS NEXT M11 (update + kernel signatures). Only
 * verification lives in the OS/bootloader: the private key never
 * ships on the device (see docs/SECURITY.md custody procedure).
 * Field arithmetic is radix-2^51 over GF(2^255-19) with __uint128
 * products; point operations are extended twisted-Edwards
 * coordinates. Verification inputs are public, so the scalar
 * multiplication is not constant-time (declared); do not reuse
 * this code for signing or secret scalars.
 *
 * Strictness (beyond the RFC 8032 cofactorless equation
 * [S]B = R + [H(R||A||M)]A): S must be < L (no malleability),
 * A and R must decode canonically (y < p, x recovered, x=0 with
 * sign bit set rejected) and must not be small-order points.
 */
#ifndef TUSHI_CRYPTO_ED25519_H
#define TUSHI_CRYPTO_ED25519_H

#include <stdint.h>

#define ED25519_PUBKEY_SIZE 32u
#define ED25519_SIG_SIZE 64u

/* One message part for ed25519_verify_parts. */
typedef struct {
    const uint8_t *data;
    uint64_t len;
} ed25519_part_t;

/* 0 = valid signature, -1 = invalid / malformed. */
int ed25519_verify(const uint8_t pubkey[ED25519_PUBKEY_SIZE],
                   const uint8_t sig[ED25519_SIG_SIZE],
                   const uint8_t *msg, uint64_t msg_len);
int ed25519_verify_parts(const uint8_t pubkey[ED25519_PUBKEY_SIZE],
                         const uint8_t sig[ED25519_SIG_SIZE],
                         const ed25519_part_t *parts, int nparts);

#endif
