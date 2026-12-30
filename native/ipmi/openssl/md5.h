/* SPDX-License-Identifier: GPL-2.0-only */
/* Only used by IPMItool's explicit IPMI 1.5 LAN transport (auth.c). */
#include <mbedtls/md5.h>
#include <stdlib.h>

typedef mbedtls_md5_context MD5_CTX;

static inline void
MD5_Init(MD5_CTX *ctx)
{
    mbedtls_md5_init(ctx);
    if (mbedtls_md5_starts(ctx)) exit(EXIT_FAILURE);
}

static inline void
MD5_Update(MD5_CTX *ctx, const unsigned char *data, size_t size)
{
    if (mbedtls_md5_update(ctx, data, size)) exit(EXIT_FAILURE);
}

static inline void
MD5_Final(unsigned char *out, MD5_CTX *ctx)
{
    if (mbedtls_md5_finish(ctx, out)) exit(EXIT_FAILURE);
    mbedtls_md5_free(ctx);
}
