/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Growable byte buffer, allocation helpers that abort on out-of-memory,
 * and a base64 encoder.
 */
#ifndef DS_DSBUF_H
#define DS_DSBUF_H

#include <stddef.h>

typedef struct ds_buf {
    unsigned char *data;
    size_t len;
    size_t cap;
} ds_buf;

void *ds_xmalloc(size_t n);
void *ds_xcalloc(size_t count, size_t size);
void *ds_xrealloc(void *p, size_t n);

void ds_buf_init(ds_buf *b);
void ds_buf_free(ds_buf *b);
void ds_buf_reserve(ds_buf *b, size_t extra);       /* room for extra more bytes */
void ds_buf_put(ds_buf *b, const void *p, size_t n);
void ds_buf_puts(ds_buf *b, const char *s);
void ds_buf_printf(ds_buf *b, const char *fmt, ...); /* vsnprintf formatting */
void ds_buf_consume(ds_buf *b, size_t n);           /* drop n bytes from the front */
void ds_buf_clear(ds_buf *b);                       /* len = 0, memory kept */

/* Writes the base64 of in[0..n) to out followed by a NUL and returns the
 * number of characters (without the NUL). out must hold
 * DS_BASE64_LEN(n) + 1 bytes. */
#define DS_BASE64_LEN(n) (4 * (((n) + 2) / 3))
size_t ds_base64(const unsigned char *in, size_t n, char *out);

#endif
