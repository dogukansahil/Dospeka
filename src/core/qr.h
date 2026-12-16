/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * QR code encoder (ISO/IEC 18004), written from the standard: byte mode,
 * versions 1 to 10, error correction level M, the mask with the lowest
 * penalty. Enough for the join address ("http://192.168.1.20:8765").
 */
#ifndef DS_QR_H
#define DS_QR_H

#include <stddef.h>

#define DS_QR_MAX_VERSION 10
#define DS_QR_MAX_SIZE (17 + 4 * DS_QR_MAX_VERSION) /* 57 modules */

typedef struct ds_qr {
    int version;   /* 1..10 */
    int size;      /* modules per side, 17 + 4 * version */
    int mask;      /* 0..7, the mask that was chosen */
    unsigned char modules[DS_QR_MAX_SIZE * DS_QR_MAX_SIZE]; /* 1 = dark */
} ds_qr;

/* Encodes data[0..n) (bytes, usually UTF-8 text) in the smallest version
 * that holds it. Returns 1 on success, 0 when it does not fit version 10.
 * The quiet zone (4 modules on each side) is not part of the matrix. */
int ds_qr_encode(const unsigned char *data, size_t n, ds_qr *q);

/* 1 when the module at column x, row y is dark (0 outside the matrix). */
int ds_qr_dark(const ds_qr *q, int x, int y);

#endif
