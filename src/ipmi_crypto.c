/* SPDX-License-Identifier: GPL-2.0-only */
#include "base.h"

#include <ipmitool/ipmi_constants.h>
#include <lanplus_crypt_impl.h>
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The library's callers assume success (including its void CBC callbacks).
 * Fail the isolated command rather than continue with an incomplete record. */
static void
failed(void)
{
    fputs("IPMI: cryptographic operation failed\n", stderr);
    exit(EXIT_FAILURE);
}

int
lanplus_seed_prng(uint32_t bytes)
{
    (void)bytes;
    return 0; /* The operating system owns the generator. */
}

int
lanplus_rand(uint8_t *buffer, uint32_t size)
{
    if (snag_random_bytes(buffer, size) < 0) failed();
    return 0;
}

uint8_t *
lanplus_HMAC(uint8_t mac, const void *key, int key_len, const uint8_t *data, int len,
    uint8_t *out, uint32_t *written)
{
    mbedtls_md_type_t type = MBEDTLS_MD_NONE;
    if (mac == IPMI_AUTH_RAKP_HMAC_SHA1 || mac == IPMI_INTEGRITY_HMAC_SHA1_96)
        type = MBEDTLS_MD_SHA1;
    if (mac == IPMI_AUTH_RAKP_HMAC_SHA256 || mac == IPMI_INTEGRITY_HMAC_SHA256_128)
        type = MBEDTLS_MD_SHA256;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(type);
    if (!md || !out || !written || key_len < 0 || len < 0 ||
        mbedtls_md_hmac(md, key, (size_t)key_len, data, (size_t)len, out)) failed();
    *written = mbedtls_md_get_size(md);
    return out;
}

static void
cbc(int mode, const uint8_t *iv, const uint8_t *key, const uint8_t *in, uint32_t len,
    uint8_t *out, uint32_t *written)
{
    mbedtls_aes_context aes;
    unsigned char chain[16];
    memcpy(chain, iv, sizeof(chain));
    mbedtls_aes_init(&aes);
    int rc = mode == MBEDTLS_AES_ENCRYPT ? mbedtls_aes_setkey_enc(&aes, key, 128) :
        mbedtls_aes_setkey_dec(&aes, key, 128);
    if (!rc) rc = mbedtls_aes_crypt_cbc(&aes, mode, len, chain, in, out);
    mbedtls_aes_free(&aes);
    if (rc) failed();
    *written = len;
}

void
lanplus_encrypt_aes_cbc_128(const uint8_t *iv, const uint8_t *key, const uint8_t *in,
    uint32_t len, uint8_t *out, uint32_t *written)
{
    cbc(MBEDTLS_AES_ENCRYPT, iv, key, in, len, out, written);
}

void
lanplus_decrypt_aes_cbc_128(const uint8_t *iv, const uint8_t *key, const uint8_t *in,
    uint32_t len, uint8_t *out, uint32_t *written)
{
    cbc(MBEDTLS_AES_DECRYPT, iv, key, in, len, out, written);
}
