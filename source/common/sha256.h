/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_SHA256_H
#define MCF_SHA256_H
#include <stddef.h>
#include <stdint.h>
void mcf_sha256(const void *data, size_t length, uint8_t out[32]);

/* The same for data that comes in parts, such as a big file. */
typedef struct {
    uint32_t h[8];
    uint64_t length;
    uint8_t rest[64]; /* what did not fill a block yet */
} mcf_sha256_state;
void mcf_sha256_begin(mcf_sha256_state *s);
void mcf_sha256_add(mcf_sha256_state *s, const void *data, size_t length);
void mcf_sha256_end(mcf_sha256_state *s, uint8_t out[32]);
#endif
