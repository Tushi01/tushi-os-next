/* Update/kernel signing public key embedded in updater+bootloader.
 *
 * THIS IS A PUBLISHED TEST KEY (seed 00 01 02 ... 1f, declared in
 * the Makefile fixture rule). It proves the mechanism and
 * authenticates NOTHING in production: anyone can sign with it.
 * Production provisioning (docs/SECURITY.md): generate the real
 * keypair offline, replace the bytes + key id below, rebuild
 * updater and bootloader, keep the private seed off-device.
 * Never commit a production private key to this repo. */
#ifndef TUSHI_CRYPTO_UPDATE_KEY_H
#define TUSHI_CRYPTO_UPDATE_KEY_H

#include <stdint.h>

#define TUSHI_UPDATE_KEY_ID "tushi-test-key-1"
static const uint8_t TUSHI_UPDATE_PUBKEY[32] = {
    0x03, 0xa1, 0x07, 0xbf, 0xf3, 0xce, 0x10, 0xbe,
    0x1d, 0x70, 0xdd, 0x18, 0xe7, 0x4b, 0xc0, 0x99,
    0x67, 0xe4, 0xd6, 0x30, 0x9b, 0xa5, 0x0d, 0x5f,
    0x1d, 0xdc, 0x86, 0x64, 0x12, 0x55, 0x31, 0xb8
};

#endif
