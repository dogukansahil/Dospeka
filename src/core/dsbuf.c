/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Growable byte buffer, abort-on-failure allocation helpers and base64.
 */
#include "dsbuf.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Running out of memory is not recoverable for a small server like this;
 * stopping at once is safer than carrying on with a NULL pointer. */
void *ds_xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

void *ds_xcalloc(size_t count, size_t size) {
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) abort();
    return p;
}

void *ds_xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) abort();
    return q;
}

void ds_buf_init(ds_buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void ds_buf_free(ds_buf *b) {
    free(b->data);
    ds_buf_init(b);
}

void ds_buf_reserve(ds_buf *b, size_t extra) {
    size_t need, cap;
    if (extra > SIZE_MAX - b->len) abort();
    need = b->len + extra;
    if (need <= b->cap) return;
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    b->data = ds_xrealloc(b->data, cap);
    b->cap = cap;
}

void ds_buf_put(ds_buf *b, const void *p, size_t n) {
    if (n == 0) return;
    ds_buf_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void ds_buf_puts(ds_buf *b, const char *s) {
    ds_buf_put(b, s, strlen(s));
}

void ds_buf_printf(ds_buf *b, const char *fmt, ...) {
    va_list ap, ap2;
    int n;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        /* vsnprintf always writes a NUL, so ask for one spare byte; it is
         * not counted in len. */
        ds_buf_reserve(b, (size_t)n + 1);
        vsnprintf((char *)b->data + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

void ds_buf_consume(ds_buf *b, size_t n) {
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}

void ds_buf_clear(ds_buf *b) {
    b->len = 0;
}

size_t ds_base64(const unsigned char *in, size_t n, char *out) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, o = 0;
    while (n - i >= 3) {
        unsigned v = ((unsigned)in[i] << 16) | ((unsigned)in[i + 1] << 8) | in[i + 2];
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = tab[(v >> 6) & 63];
        out[o++] = tab[v & 63];
        i += 3;
    }
    if (n - i == 1) {
        unsigned v = (unsigned)in[i] << 16;
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = '=';
        out[o++] = '=';
    } else if (n - i == 2) {
        unsigned v = ((unsigned)in[i] << 16) | ((unsigned)in[i + 1] << 8);
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = tab[(v >> 6) & 63];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}
