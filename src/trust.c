/* SPDX-License-Identifier: GPL-2.0-only */
#include "trust.h"

#ifdef SNAJPAGENT_CA_BUNDLE
#include <stdint.h>
#include <stdlib.h>
#include <zstd.h>

unsigned char *
snag_trust_bundle(size_t *length)
{
    static const unsigned char compressed[] = {
#include SNAJPAGENT_CA_BUNDLE
    };
    unsigned long long size = ZSTD_getFrameContentSize(compressed, sizeof(compressed));
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || size >= SIZE_MAX)
        return NULL;
    unsigned char *pem = malloc((size_t)size + 1u);
    if (!pem) return NULL;
    size_t decoded = ZSTD_decompress(pem, (size_t)size, compressed, sizeof(compressed));
    if (ZSTD_isError(decoded) || decoded != size) {
        free(pem);
        return NULL;
    }
    pem[decoded] = '\0';
    *length = decoded + 1u;
    return pem;
}
#endif
