/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * SHA-1 (FIPS 180-4). Used only for the WebSocket handshake, where the
 * protocol requires it; it is not used for anything security related.
 */
#ifndef DS_SHA1_H
#define DS_SHA1_H

#include <stddef.h>
#include <stdint.h>

typedef struct ds_sha1_ctx {
    uint32_t h[5];
    uint64_t total;          /* bytes hashed so far */
    unsigned char block[64];
    size_t used;             /* bytes in block */
} ds_sha1_ctx;

void ds_sha1_init(ds_sha1_ctx *c);
void ds_sha1_update(ds_sha1_ctx *c, const void *data, size_t n);
void ds_sha1_final(ds_sha1_ctx *c, unsigned char out[20]);

/* One call: digest of data[0..n). */
void ds_sha1(const void *data, size_t n, unsigned char out[20]);

#endif
