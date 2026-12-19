// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>
#include <string.h>
#define PSA_SUCCESS 0
#define PSA_ALG_SHA_256 1
static inline int psa_crypto_init(void) { return PSA_SUCCESS; }
static inline int psa_hash_compute(int alg, const uint8_t *input, size_t size,
                                   uint8_t *out, size_t cap, size_t *len)
{
    if (alg != PSA_ALG_SHA_256 || !input || !size || cap != 32) return -1;
    *len = cap;
    memset(out, 0, cap);
    return PSA_SUCCESS;
}
