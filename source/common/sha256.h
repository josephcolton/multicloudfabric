/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_SHA256_H
#define MCF_SHA256_H
#include <stddef.h>
#include <stdint.h>
/* Hashes short text, up to 1000 bytes. */
void mcf_sha256(const void *data, size_t length, uint8_t out[32]);
#endif
