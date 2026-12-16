/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * mkicon: renders the Dospeka logo (src/core/icon.c, pure geometry) and
 * writes it as a multi-resolution .ico or as a single PNG.
 *
 * Usage: mkicon <output.ico>   or   mkicon --png <size> <output.png>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/dsbuf.h"
#include "core/icon.h"
#include "core/png.h"

static double margin_for(int size)
{
    return size <= 16 ? 0.0 : size <= 32 ? 0.03 : 0.06;
}

static void put16(ds_buf *b, unsigned v)
{
    unsigned char c[2];
    c[0] = (unsigned char)(v & 255);
    c[1] = (unsigned char)((v >> 8) & 255);
    ds_buf_put(b, c, 2);
}

static void put32(ds_buf *b, unsigned long v)
{
    put16(b, (unsigned)(v & 0xFFFF));
    put16(b, (unsigned)((v >> 16) & 0xFFFF));
}

static int write_file(const char *path, const ds_buf *b)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        return 1;
    }
    if (fwrite(b->data, 1, b->len, f) != b->len) {
        perror(path);
        fclose(f);
        return 1;
    }
    return fclose(f) ? 1 : 0;
}

/* One ICO image: a PNG (256 px) or a 32-bit BGRA DIB, rows bottom-up, plus
 * an all-zero AND mask (the alpha channel does the work). */
static void make_image(ds_buf *img, int s)
{
    unsigned char *rgba = (unsigned char *)ds_xcalloc((size_t)s * s, 4);
    ds_icon_render(s, margin_for(s), rgba);
    if (s >= 256) {
        ds_png_rgba(img, rgba, s, s);
    } else {
        int x, y;
        size_t mask = (size_t)((s + 31) / 32) * 4 * (size_t)s;
        put32(img, 40);
        put32(img, (unsigned long)s);
        put32(img, (unsigned long)s * 2);
        put16(img, 1);
        put16(img, 32);
        put32(img, 0);
        put32(img, (unsigned long)s * s * 4);
        put32(img, 0);
        put32(img, 0);
        put32(img, 0);
        put32(img, 0);
        for (y = s - 1; y >= 0; y--) {
            for (x = 0; x < s; x++) {
                const unsigned char *p = rgba + ((size_t)y * s + x) * 4;
                unsigned char bgra[4];
                bgra[0] = p[2];
                bgra[1] = p[1];
                bgra[2] = p[0];
                bgra[3] = p[3];
                ds_buf_put(img, bgra, 4);
            }
        }
        ds_buf_reserve(img, mask);
        memset(img->data + img->len, 0, mask);
        img->len += mask;
    }
    free(rgba);
}

static int write_ico(const char *path)
{
    static const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 128, 256};
    enum { COUNT = (int)(sizeof sizes / sizeof sizes[0]) };
    ds_buf imgs[COUNT], out;
    unsigned long offset = 6 + 16UL * COUNT;
    int i, rc;

    ds_buf_init(&out);
    put16(&out, 0);
    put16(&out, 1);
    put16(&out, COUNT);
    for (i = 0; i < COUNT; i++) {
        int s = sizes[i];
        unsigned char dim;
        ds_buf_init(&imgs[i]);
        make_image(&imgs[i], s);
        dim = (unsigned char)(s >= 256 ? 0 : s); /* 0 means 256 */
        ds_buf_put(&out, &dim, 1);
        ds_buf_put(&out, &dim, 1);
        ds_buf_put(&out, "\0\0", 2); /* palette size, reserved */
        put16(&out, 1);              /* planes */
        put16(&out, 32);             /* bits per pixel */
        put32(&out, (unsigned long)imgs[i].len);
        put32(&out, offset);
        offset += (unsigned long)imgs[i].len;
    }
    for (i = 0; i < COUNT; i++) {
        ds_buf_put(&out, imgs[i].data, imgs[i].len);
        ds_buf_free(&imgs[i]);
    }
    rc = write_file(path, &out);
    ds_buf_free(&out);
    return rc;
}

static int write_png(const char *path, int s)
{
    unsigned char *rgba = (unsigned char *)ds_xcalloc((size_t)s * s, 4);
    ds_buf out;
    int rc;
    ds_icon_render(s, margin_for(s), rgba);
    ds_buf_init(&out);
    ds_png_rgba(&out, rgba, s, s);
    rc = write_file(path, &out);
    ds_buf_free(&out);
    free(rgba);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--png") == 0) {
        int s = atoi(argv[2]);
        if (s < 16 || s > 1024) return 2;
        return write_png(argv[3], s);
    }
    if (argc != 2) {
        fprintf(stderr, "usage: mkicon <output.ico> | mkicon --png <size> <output.png>\n");
        return 2;
    }
    return write_ico(argv[1]);
}
