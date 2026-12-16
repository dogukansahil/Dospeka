/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * QR code encoder written from ISO/IEC 18004: byte mode, versions 1 to 10,
 * error correction level M. Builds the codewords (header, data, terminator,
 * pad), adds Reed-Solomon error correction per block, interleaves, draws the
 * function patterns, places the bits in the zigzag order and keeps the mask
 * with the lowest penalty score. Modules are stored row by row with a stride
 * of q->size (modules[y * size + x]).
 */
#include "qr.h"

#include <string.h>

#define QR_MAX_CODEWORDS 346 /* version 10 */
#define QR_MAX_DATA 216      /* version 10, level M */
#define QR_MAX_EC 30
#define QR_MAX_BLOCKS 5

/* Level M block structure, from the error correction characteristics table:
 * total codewords, EC codewords per block, then (count, data codewords) for
 * the two block groups. */
typedef struct qr_blocks {
    int total;
    int ec_per_block;
    int g1_count, g1_data;
    int g2_count, g2_data;
} qr_blocks;

static const qr_blocks qr_level_m[DS_QR_MAX_VERSION + 1] = {
    {0, 0, 0, 0, 0, 0},
    {26, 10, 1, 16, 0, 0},
    {44, 16, 1, 28, 0, 0},
    {70, 26, 1, 44, 0, 0},
    {100, 18, 2, 32, 0, 0},
    {134, 24, 2, 43, 0, 0},
    {172, 16, 4, 27, 0, 0},
    {196, 18, 4, 31, 0, 0},
    {242, 22, 2, 38, 2, 39},
    {292, 22, 3, 36, 2, 37},
    {346, 26, 4, 43, 1, 44},
};

/* Row/column centres of the alignment patterns (Annex E); 0 ends a list. */
static const unsigned char qr_align[DS_QR_MAX_VERSION + 1][4] = {
    {0}, {0},
    {6, 18}, {6, 22}, {6, 26}, {6, 30}, {6, 34},
    {6, 22, 38}, {6, 24, 42}, {6, 26, 46}, {6, 28, 50},
};

/* ---- GF(256) and Reed-Solomon ------------------------------------------ */

/* Carry-less multiplication reduced by x^8 + x^4 + x^3 + x^2 + 1 (0x11D).
 * No tables, so there is no shared state to initialise. */
static unsigned char gf_mul(unsigned char a, unsigned char b)
{
    unsigned x = a, y = b, r = 0;
    while (y) {
        if (y & 1u) {
            r ^= x;
        }
        y >>= 1;
        x <<= 1;
        if (x & 0x100u) {
            x ^= 0x11Du;
        }
    }
    return (unsigned char)r;
}

/* Generator g(x) = (x - a^0)(x - a^1)...(x - a^(n-1)). gen[0] is the
 * coefficient of x^n (always 1), gen[n] the constant term. */
static void rs_generator(int n, unsigned char *gen)
{
    int i, j;
    unsigned char alpha_i = 1; /* a^i, a = 2 */
    memset(gen, 0, (size_t)n + 1);
    gen[0] = 1;
    for (i = 0; i < n; i++) {
        /* Multiply by (x + a^i); in GF(2^8) minus is plus. */
        for (j = i + 1; j > 0; j--) {
            gen[j] = (unsigned char)(gen[j] ^ gf_mul(gen[j - 1], alpha_i));
        }
        alpha_i = gf_mul(alpha_i, 2);
    }
}

/* Remainder of data(x) * x^n divided by g(x): the EC codewords. */
static void rs_remainder(const unsigned char *data, int len, const unsigned char *gen,
                         int n, unsigned char *ec)
{
    int i, j;
    memset(ec, 0, (size_t)n);
    for (i = 0; i < len; i++) {
        unsigned char factor = (unsigned char)(data[i] ^ ec[0]);
        memmove(ec, ec + 1, (size_t)n - 1);
        ec[n - 1] = 0;
        for (j = 0; j < n; j++) {
            ec[j] = (unsigned char)(ec[j] ^ gf_mul(gen[j + 1], factor));
        }
    }
}

/* ---- Codeword construction ----------------------------------------------- */

static void put_bits(unsigned char *buf, int *pos, unsigned value, int count)
{
    int i;
    for (i = count - 1; i >= 0; i--) {
        if ((value >> i) & 1u) {
            buf[*pos >> 3] = (unsigned char)(buf[*pos >> 3] | (0x80 >> (*pos & 7)));
        }
        (*pos)++;
    }
}

static int data_codewords(int version)
{
    const qr_blocks *b = &qr_level_m[version];
    return b->g1_count * b->g1_data + b->g2_count * b->g2_data;
}

static int count_bits(int version)
{
    return version < 10 ? 8 : 16;
}

/* Fills out[0..total) with the final, interleaved codeword sequence. */
static void build_codewords(const unsigned char *data, size_t n, int version, unsigned char *out)
{
    const qr_blocks *b = &qr_level_m[version];
    unsigned char buf[QR_MAX_DATA];
    unsigned char ec[QR_MAX_BLOCKS][QR_MAX_EC];
    unsigned char gen[QR_MAX_EC + 1];
    int capacity = data_codewords(version);
    int nblocks = b->g1_count + b->g2_count;
    int pos = 0, i, k, offset, o, maxlen;
    int start[QR_MAX_BLOCKS], len[QR_MAX_BLOCKS];
    size_t j;

    memset(buf, 0, sizeof(buf));
    put_bits(buf, &pos, 4u, 4); /* byte mode indicator 0100 */
    put_bits(buf, &pos, (unsigned)n, count_bits(version));
    for (j = 0; j < n; j++) {
        put_bits(buf, &pos, data[j], 8);
    }
    /* Terminator: up to four zero bits, then pad to a byte boundary (the
     * buffer is already zero, so only the position moves). */
    for (i = 0; i < 4 && pos < capacity * 8; i++) {
        pos++;
    }
    pos = (pos + 7) & ~7;
    for (k = pos / 8, i = 0; k < capacity; k++, i++) {
        buf[k] = (unsigned char)((i & 1) ? 0x11 : 0xEC);
    }

    rs_generator(b->ec_per_block, gen);
    offset = 0;
    maxlen = 0;
    for (i = 0; i < nblocks; i++) {
        start[i] = offset;
        len[i] = i < b->g1_count ? b->g1_data : b->g2_data;
        rs_remainder(buf + offset, len[i], gen, b->ec_per_block, ec[i]);
        offset += len[i];
        if (len[i] > maxlen) {
            maxlen = len[i];
        }
    }

    o = 0;
    for (k = 0; k < maxlen; k++) {
        for (i = 0; i < nblocks; i++) {
            if (k < len[i]) {
                out[o++] = buf[start[i] + k];
            }
        }
    }
    for (k = 0; k < b->ec_per_block; k++) {
        for (i = 0; i < nblocks; i++) {
            out[o++] = ec[i][k];
        }
    }
}

/* ---- Matrix ------------------------------------------------------------- */

typedef struct qr_grid {
    int size;
    unsigned char dark[DS_QR_MAX_SIZE * DS_QR_MAX_SIZE];
    unsigned char func[DS_QR_MAX_SIZE * DS_QR_MAX_SIZE]; /* 1 = function module */
} qr_grid;

static void set_func(qr_grid *g, int x, int y, int dark)
{
    if (x < 0 || y < 0 || x >= g->size || y >= g->size) {
        return;
    }
    g->dark[y * g->size + x] = (unsigned char)(dark ? 1 : 0);
    g->func[y * g->size + x] = 1;
}

/* 7x7 finder plus its one module light separator, centred on (cx, cy). */
static void draw_finder(qr_grid *g, int cx, int cy)
{
    int dx, dy;
    for (dy = -4; dy <= 4; dy++) {
        for (dx = -4; dx <= 4; dx++) {
            int ring = dx < 0 ? -dx : dx;
            int ay = dy < 0 ? -dy : dy;
            if (ay > ring) {
                ring = ay;
            }
            /* Ring 0..1 dark centre, 2 light, 3 dark border, 4 separator. */
            set_func(g, cx + dx, cy + dy, ring != 2 && ring != 4);
        }
    }
}

static void draw_alignment(qr_grid *g, int cx, int cy)
{
    int dx, dy;
    for (dy = -2; dy <= 2; dy++) {
        for (dx = -2; dx <= 2; dx++) {
            int ring = dx < 0 ? -dx : dx;
            int ay = dy < 0 ? -dy : dy;
            if (ay > ring) {
                ring = ay;
            }
            set_func(g, cx + dx, cy + dy, ring != 1);
        }
    }
}

/* BCH(15,5) format word for level M (bits 00) and the mask, XOR 0x5412. */
static unsigned format_bits(int mask)
{
    unsigned data = (0u << 3) | (unsigned)mask;
    unsigned rem = data << 10;
    int i;
    for (i = 14; i >= 10; i--) {
        if (rem & (1u << i)) {
            rem ^= 0x537u << (i - 10);
        }
    }
    return ((data << 10) | rem) ^ 0x5412u;
}

/* BCH(18,6) version word. */
static unsigned version_bits(int version)
{
    unsigned rem = (unsigned)version << 12;
    int i;
    for (i = 17; i >= 12; i--) {
        if (rem & (1u << i)) {
            rem ^= 0x1F25u << (i - 12);
        }
    }
    return ((unsigned)version << 12) | rem;
}

/* Writes both copies of the format information; bit 0 is the least
 * significant bit of the 15-bit word. */
static void draw_format(qr_grid *g, int mask)
{
    unsigned bits = format_bits(mask);
    int s = g->size, i;
    for (i = 0; i < 15; i++) {
        int b = (int)((bits >> i) & 1u);
        /* Copy around the top-left finder. */
        if (i < 6) {
            set_func(g, 8, i, b);
        } else if (i < 8) {
            set_func(g, 8, i + 1, b); /* skips the timing row */
        } else if (i == 8) {
            set_func(g, 7, 8, b);
        } else {
            set_func(g, 14 - i, 8, b);
        }
        /* Copy split between the top-right and bottom-left finders. */
        if (i < 8) {
            set_func(g, s - 1 - i, 8, b);
        } else {
            set_func(g, 8, s - 15 + i, b);
        }
    }
    set_func(g, 8, s - 8, 1); /* the dark module */
}

static void draw_version(qr_grid *g, int version)
{
    unsigned bits;
    int s = g->size, i;
    if (version < 7) {
        return;
    }
    bits = version_bits(version);
    for (i = 0; i < 18; i++) {
        int b = (int)((bits >> i) & 1u);
        set_func(g, i / 3, s - 11 + i % 3, b); /* bottom-left */
        set_func(g, s - 11 + i % 3, i / 3, b); /* top-right */
    }
}

static void draw_function_patterns(qr_grid *g, int version)
{
    const unsigned char *a = qr_align[version];
    int s = g->size, i, j, n = 0;

    for (i = 8; i < s - 8; i++) {
        set_func(g, i, 6, (i & 1) == 0);
        set_func(g, 6, i, (i & 1) == 0);
    }
    draw_finder(g, 3, 3);
    draw_finder(g, s - 4, 3);
    draw_finder(g, 3, s - 4);

    while (n < 4 && a[n] != 0) {
        n++;
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) {
            /* The three corners taken by finder patterns get none. */
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) {
                continue;
            }
            draw_alignment(g, a[i], a[j]);
        }
    }
    /* Reserve the format and version areas; real bits come later. */
    draw_format(g, 0);
    draw_version(g, version);
}

/* Zigzag placement: column pairs from the right, alternating up and down,
 * right module before left, skipping function modules and the vertical
 * timing column. Leftover modules get remainder bits (zero). */
static void place_data(qr_grid *g, const unsigned char *cw, int count)
{
    int s = g->size, bit = 0, total = count * 8;
    int right, k, upward = 1;
    for (right = s - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (k = 0; k < s; k++) {
            int y = upward ? s - 1 - k : k;
            int c;
            for (c = 0; c < 2; c++) {
                int x = right - c;
                int idx = y * s + x;
                if (g->func[idx]) {
                    continue;
                }
                if (bit < total) {
                    g->dark[idx] = (unsigned char)((cw[bit >> 3] >> (7 - (bit & 7))) & 1);
                    bit++;
                } else {
                    g->dark[idx] = 0;
                }
            }
        }
        upward = !upward;
    }
}

static int mask_hit(int mask, int x, int y)
{
    int i = y, j = x;
    switch (mask) {
    case 0: return (i + j) % 2 == 0;
    case 1: return i % 2 == 0;
    case 2: return j % 3 == 0;
    case 3: return (i + j) % 3 == 0;
    case 4: return (i / 2 + j / 3) % 2 == 0;
    case 5: return (i * j) % 2 + (i * j) % 3 == 0;
    case 6: return ((i * j) % 2 + (i * j) % 3) % 2 == 0;
    default: return ((i + j) % 2 + (i * j) % 3) % 2 == 0;
    }
}

/* XOR is its own inverse, so applying the same mask twice undoes it. */
static void apply_mask(qr_grid *g, int mask)
{
    int s = g->size, x, y;
    for (y = 0; y < s; y++) {
        for (x = 0; x < s; x++) {
            int idx = y * s + x;
            if (!g->func[idx] && mask_hit(mask, x, y)) {
                g->dark[idx] ^= 1;
            }
        }
    }
}

/* ---- Penalty (evaluation of masking results) --------------------------- */

/* Module along a row (horiz) or a column; outside the symbol is light, as
 * the quiet zone is. */
static int line_module(const qr_grid *g, int line, int k, int horiz)
{
    if (k < 0 || k >= g->size) {
        return 0;
    }
    return horiz ? g->dark[line * g->size + k] : g->dark[k * g->size + line];
}

static long penalty_line(const qr_grid *g, int line, int horiz)
{
    static const unsigned char finder_like[7] = {1, 0, 1, 1, 1, 0, 1};
    int s = g->size, k, run = 1;
    long score = 0;

    /* N1: five or more same coloured modules in a row: 3 + (run - 5). */
    for (k = 1; k <= s; k++) {
        if (k < s && line_module(g, line, k, horiz) == line_module(g, line, k - 1, horiz)) {
            run++;
            continue;
        }
        if (run >= 5) {
            score += 3 + (run - 5);
        }
        run = 1;
    }

    /* N3: 1:1:3:1:1 dark-light-dark-dark-dark-light-dark preceded or
     * followed by four light modules. The table scores the existence of the
     * pattern, so one occurrence counts once even when both sides are light. */
    for (k = 0; k + 7 <= s; k++) {
        int m, match = 1, before = 1, after = 1;
        for (m = 0; m < 7 && match; m++) {
            if (line_module(g, line, k + m, horiz) != finder_like[m]) {
                match = 0;
            }
        }
        if (!match) {
            continue;
        }
        for (m = 1; m <= 4; m++) {
            if (line_module(g, line, k - m, horiz)) {
                before = 0;
            }
            if (line_module(g, line, k + 6 + m, horiz)) {
                after = 0;
            }
        }
        if (before || after) {
            score += 40;
        }
    }
    return score;
}

static long penalty(const qr_grid *g)
{
    int s = g->size, x, y, dark = 0, total = s * s;
    long score = 0, k;

    for (y = 0; y < s; y++) {
        score += penalty_line(g, y, 1);
        score += penalty_line(g, y, 0);
    }
    /* N2: every 2x2 block of one colour, overlapping blocks counted. */
    for (y = 0; y + 1 < s; y++) {
        for (x = 0; x + 1 < s; x++) {
            int c = g->dark[y * s + x];
            if (g->dark[y * s + x + 1] == c && g->dark[(y + 1) * s + x] == c &&
                g->dark[(y + 1) * s + x + 1] == c) {
                score += 3;
            }
        }
    }
    /* N4: 10 points per full 5% step away from half dark. */
    for (x = 0; x < total; x++) {
        dark += g->dark[x];
    }
    k = (long)(dark * 20 - total * 10);
    if (k < 0) {
        k = -k;
    }
    score += 10 * (k / total);
    return score;
}

/* ---- Public ------------------------------------------------------------- */

int ds_qr_encode(const unsigned char *data, size_t n, ds_qr *q)
{
    qr_grid g; /* about 6.5 KB on the stack; no static state, so reentrant */
    unsigned char cw[QR_MAX_CODEWORDS];
    int version, mask, best_mask = 0;
    long best = -1;

    if (!q || (!data && n > 0)) {
        return 0;
    }
    for (version = 1; version <= DS_QR_MAX_VERSION; version++) {
        int header_bits = 4 + count_bits(version);
        if ((long)n * 8 + header_bits <= (long)data_codewords(version) * 8) {
            break;
        }
    }
    if (version > DS_QR_MAX_VERSION) {
        return 0;
    }

    build_codewords(data, n, version, cw);

    memset(&g, 0, sizeof(g));
    g.size = 17 + 4 * version;
    draw_function_patterns(&g, version);
    place_data(&g, cw, qr_level_m[version].total);

    for (mask = 0; mask < 8; mask++) {
        long score;
        apply_mask(&g, mask);
        draw_format(&g, mask);
        score = penalty(&g);
        if (best < 0 || score < best) {
            best = score;
            best_mask = mask;
        }
        apply_mask(&g, mask);
    }
    apply_mask(&g, best_mask);
    draw_format(&g, best_mask);

    memset(q, 0, sizeof(*q));
    q->version = version;
    q->size = g.size;
    q->mask = best_mask;
    memcpy(q->modules, g.dark, (size_t)g.size * (size_t)g.size);
    return 1;
}

int ds_qr_dark(const ds_qr *q, int x, int y)
{
    if (!q || x < 0 || y < 0 || x >= q->size || y >= q->size) {
        return 0;
    }
    return q->modules[y * q->size + x] != 0;
}
