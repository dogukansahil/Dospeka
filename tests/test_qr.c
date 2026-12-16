/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Tests for the QR encoder. Besides structural checks (size, finders,
 * timing, dark module, format and version words) it reads the symbol back
 * with a small independent reader: unmask, zigzag read, deinterleave, check
 * that every block divides by the Reed-Solomon generator, and parse the
 * byte mode segment to get the original data again.
 */
#include "check.h"
#include "core/qr.h"

/* ---- Independent helpers (deliberately not shared with qr.c) ------------ */

static int t_gf_mul(int a, int b)
{
    int r = 0, i;
    for (i = 7; i >= 0; i--) {
        r <<= 1;
        if (r & 0x100) {
            r ^= 0x11D;
        }
        if ((b >> i) & 1) {
            r ^= a;
        }
    }
    return r;
}

/* Remainder of the 15-bit (or 18-bit) word divided by a BCH generator. */
static unsigned t_bch_rem(unsigned word, int bits, unsigned gen, int gen_bits)
{
    int i;
    for (i = bits - 1; i >= gen_bits - 1; i--) {
        if (word & (1u << i)) {
            word ^= gen << (i - (gen_bits - 1));
        }
    }
    return word;
}

static int t_dark(const ds_qr *q, int x, int y)
{
    return ds_qr_dark(q, x, y);
}

static int t_finder_ok(const ds_qr *q, int ox, int oy)
{
    int x, y;
    for (y = 0; y < 7; y++) {
        for (x = 0; x < 7; x++) {
            int edge = x == 0 || y == 0 || x == 6 || y == 6;
            int core = x >= 2 && x <= 4 && y >= 2 && y <= 4;
            if (t_dark(q, ox + x, oy + y) != (edge || core)) {
                return 0;
            }
        }
    }
    return 1;
}

/* Format word read from the copy around the top-left finder, MSB first:
 * row 8 columns 0..5, 7, then (8,8), then column 8 rows 7, 5..0. */
static unsigned t_format_copy1(const ds_qr *q)
{
    unsigned w = 0;
    int i;
    for (i = 0; i <= 5; i++) {
        w = (w << 1) | (unsigned)t_dark(q, i, 8);
    }
    w = (w << 1) | (unsigned)t_dark(q, 7, 8);
    w = (w << 1) | (unsigned)t_dark(q, 8, 8);
    w = (w << 1) | (unsigned)t_dark(q, 8, 7);
    for (i = 5; i >= 0; i--) {
        w = (w << 1) | (unsigned)t_dark(q, 8, i);
    }
    return w;
}

/* Second copy, MSB first: column 8 from the bottom row up (7 modules),
 * then row 8 from column size-8 to the right edge. */
static unsigned t_format_copy2(const ds_qr *q)
{
    unsigned w = 0;
    int s = q->size, i;
    for (i = 0; i < 7; i++) {
        w = (w << 1) | (unsigned)t_dark(q, 8, s - 1 - i);
    }
    for (i = 0; i < 8; i++) {
        w = (w << 1) | (unsigned)t_dark(q, s - 8 + i, 8);
    }
    return w;
}

static const int t_align[11][3] = {
    {0}, {0}, {18}, {22}, {26}, {30}, {34}, {22, 38}, {24, 42}, {26, 46}, {28, 50},
};

/* 1 when (x, y) is a function module of a symbol of this version. */
static int t_is_function(int version, int x, int y)
{
    int s = 17 + 4 * version, c[4], n = 1, i, j;
    if ((x < 9 && y < 9) || (x >= s - 8 && y < 9) || (x < 9 && y >= s - 8)) {
        return 1; /* finders, separators, format areas, dark module */
    }
    if (x == 6 || y == 6) {
        return 1;
    }
    if (version >= 7 && ((x < 6 && y >= s - 11) || (y < 6 && x >= s - 11))) {
        return 1;
    }
    c[0] = 6;
    for (i = 0; i < 3 && t_align[version][i]; i++) {
        c[n++] = t_align[version][i];
    }
    if (version == 1) {
        n = 0;
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < n; j++) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) {
                continue;
            }
            if (x >= c[i] - 2 && x <= c[i] + 2 && y >= c[j] - 2 && y <= c[j] + 2) {
                return 1;
            }
        }
    }
    return 0;
}

static int t_mask(int m, int x, int y)
{
    int i = y, j = x;
    switch (m) {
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

/* Level M: total codewords, EC per block, blocks and data size of group 1
 * and group 2 (written out again here so a typo in qr.c cannot hide). */
static const int t_blocks[11][6] = {
    {0}, {26, 10, 1, 16, 0, 0}, {44, 16, 1, 28, 0, 0}, {70, 26, 1, 44, 0, 0},
    {100, 18, 2, 32, 0, 0}, {134, 24, 2, 43, 0, 0}, {172, 16, 4, 27, 0, 0},
    {196, 18, 4, 31, 0, 0}, {242, 22, 2, 38, 2, 39}, {292, 22, 3, 36, 2, 37},
    {346, 26, 4, 43, 1, 44},
};

/* Reads the symbol back. Returns the data length, or -1 when a block fails
 * the Reed-Solomon check or the segment does not parse. */
static int t_read_back(const ds_qr *q, unsigned char *out, int *rs_blocks_ok)
{
    unsigned char raw[346], data[216];
    unsigned char blocks[5][80];
    int v = q->version, s = q->size, nbits = 0, upward = 1, right, k, c;
    int nb, ec, total, i, j, o, pos, mode, len, maxlen;
    int lens[5];

    for (i = 0; i < 346; i++) {
        raw[i] = 0;
    }
    total = t_blocks[v][0];
    for (right = s - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (k = 0; k < s; k++) {
            int y = upward ? s - 1 - k : k;
            for (c = 0; c < 2; c++) {
                int x = right - c, bit;
                if (t_is_function(v, x, y)) {
                    continue;
                }
                if (nbits < total * 8) {
                    bit = t_dark(q, x, y) ^ t_mask(q->mask, x, y);
                    raw[nbits >> 3] = (unsigned char)(raw[nbits >> 3] | (bit << (7 - (nbits & 7))));
                }
                nbits++;
            }
        }
        upward = !upward;
    }
    if (nbits < total * 8) {
        return -1;
    }

    /* Deinterleave. */
    nb = t_blocks[v][2] + t_blocks[v][4];
    ec = t_blocks[v][1];
    maxlen = 0;
    for (i = 0; i < nb; i++) {
        lens[i] = i < t_blocks[v][2] ? t_blocks[v][3] : t_blocks[v][5];
        if (lens[i] > maxlen) {
            maxlen = lens[i];
        }
    }
    o = 0;
    for (k = 0; k < maxlen; k++) {
        for (i = 0; i < nb; i++) {
            if (k < lens[i]) {
                blocks[i][k] = raw[o++];
            }
        }
    }
    for (k = 0; k < ec; k++) {
        for (i = 0; i < nb; i++) {
            blocks[i][lens[i] + k] = raw[o++];
        }
    }

    /* RS check: the whole block, as a polynomial, divided by
     * g(x) = prod (x - a^i), i = 0..ec-1, leaves no remainder. */
    *rs_blocks_ok = 0;
    for (i = 0; i < nb; i++) {
        int gen[31], rem[80], a = 1, n = lens[i] + ec, zero = 1;
        for (j = 0; j <= ec; j++) {
            gen[j] = 0;
        }
        gen[0] = 1;
        for (j = 0; j < ec; j++) {
            int m;
            for (m = j + 1; m > 0; m--) {
                gen[m] ^= t_gf_mul(gen[m - 1], a);
            }
            a = t_gf_mul(a, 2);
        }
        for (j = 0; j < n; j++) {
            rem[j] = blocks[i][j];
        }
        for (j = 0; j + ec < n; j++) {
            int f = rem[j], m;
            if (f == 0) {
                continue;
            }
            for (m = 0; m <= ec; m++) {
                rem[j + m] ^= t_gf_mul(gen[m], f);
            }
        }
        for (j = n - ec; j < n; j++) {
            if (rem[j]) {
                zero = 0;
            }
        }
        *rs_blocks_ok += zero;
    }
    if (*rs_blocks_ok != nb) {
        return -1;
    }

    o = 0;
    for (i = 0; i < nb; i++) {
        for (k = 0; k < lens[i]; k++) {
            data[o++] = blocks[i][k];
        }
    }
    /* Byte mode segment: 0100, count, bytes, terminator, 0xEC/0x11 pads. */
    pos = 0;
    mode = data[0] >> 4;
    if (mode != 4) {
        return -1;
    }
    pos = 4;
    len = 0;
    for (k = 0; k < (v < 10 ? 8 : 16); k++, pos++) {
        len = (len << 1) | ((data[pos >> 3] >> (7 - (pos & 7))) & 1);
    }
    if (pos + len * 8 > o * 8) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        int b = 0;
        for (k = 0; k < 8; k++, pos++) {
            b = (b << 1) | ((data[pos >> 3] >> (7 - (pos & 7))) & 1);
        }
        out[i] = (unsigned char)b;
    }
    /* Terminator and padding. */
    for (k = 0; k < 4 && pos < o * 8; k++, pos++) {
        if ((data[pos >> 3] >> (7 - (pos & 7))) & 1) {
            return -1;
        }
    }
    while (pos & 7) {
        if ((data[pos >> 3] >> (7 - (pos & 7))) & 1) {
            return -1;
        }
        pos++;
    }
    for (k = 0; pos / 8 < o; pos += 8, k++) {
        if (data[pos / 8] != ((k & 1) ? 0x11 : 0xEC)) {
            return -1;
        }
    }
    return len;
}

static unsigned long t_hash(const ds_qr *q)
{
    unsigned long h = 2166136261ul;
    int x, y;
    for (y = 0; y < q->size; y++) {
        for (x = 0; x < q->size; x++) {
            h = ((h ^ (unsigned long)t_dark(q, x, y)) * 16777619ul) & 0xFFFFFFFFul;
        }
    }
    return h;
}

/* Every structural and read-back check for one encoded symbol. */
static void t_check_symbol(const unsigned char *msg, int n, int want_version)
{
    static ds_qr q;
    unsigned char back[256];
    unsigned f1, f2, fdata;
    int s, i, ok, rs_ok = 0, got;

    CHECK(ds_qr_encode(msg, (size_t)n, &q) == 1);
    CHECK(q.version == want_version);
    s = q.size;
    CHECK(s == 17 + 4 * q.version);
    CHECK(q.mask >= 0 && q.mask <= 7);

    CHECK(t_finder_ok(&q, 0, 0));
    CHECK(t_finder_ok(&q, s - 7, 0));
    CHECK(t_finder_ok(&q, 0, s - 7));
    /* Separators are light. */
    ok = 1;
    for (i = 0; i < 8; i++) {
        if (t_dark(&q, 7, i) || t_dark(&q, i, 7) || t_dark(&q, s - 8, i) ||
            t_dark(&q, s - 1 - i, 7) || t_dark(&q, 7, s - 1 - i) || t_dark(&q, i, s - 8)) {
            ok = 0;
        }
    }
    CHECK(ok);
    /* Timing patterns alternate, dark on even indexes. */
    ok = 1;
    for (i = 8; i < s - 8; i++) {
        if (t_dark(&q, i, 6) != ((i & 1) == 0) || t_dark(&q, 6, i) != ((i & 1) == 0)) {
            ok = 0;
        }
    }
    CHECK(ok);
    CHECK(t_dark(&q, 8, 4 * q.version + 9) == 1);

    /* Format: both copies equal, valid BCH(15,5), level M (00), the mask. */
    f1 = t_format_copy1(&q);
    f2 = t_format_copy2(&q);
    CHECK(f1 == f2);
    fdata = f1 ^ 0x5412u;
    CHECK(t_bch_rem(fdata, 15, 0x537u, 11) == 0);
    CHECK(((fdata >> 13) & 3u) == 0u);
    CHECK((int)((fdata >> 10) & 7u) == q.mask);

    /* Version information from v7, both copies, valid BCH(18,6). */
    if (q.version >= 7) {
        unsigned w1 = 0, w2 = 0;
        for (i = 17; i >= 0; i--) {
            w1 = (w1 << 1) | (unsigned)t_dark(&q, i / 3, s - 11 + i % 3);
            w2 = (w2 << 1) | (unsigned)t_dark(&q, s - 11 + i % 3, i / 3);
        }
        CHECK(w1 == w2);
        CHECK((int)(w1 >> 12) == q.version);
        CHECK(t_bch_rem(w1, 18, 0x1F25u, 13) == 0);
    }

    got = t_read_back(&q, back, &rs_ok);
    CHECK(rs_ok == t_blocks[q.version][2] + t_blocks[q.version][4]);
    CHECK(got == n);
    CHECK(got == n && memcmp(back, msg, (size_t)n) == 0);
}

void test_qr(void)
{
    static const int edge[10] = {14, 26, 42, 62, 84, 106, 122, 152, 180, 213};
    static ds_qr a, b;
    unsigned char buf[256];
    const char *url = "http://192.168.1.20:8765";
    int v, i;

    for (i = 0; i < 256; i++) {
        buf[i] = (unsigned char)('a' + (i * 7) % 26);
    }
    /* Capacity edges: the largest length of each version and one more. */
    for (v = 1; v <= 10; v++) {
        t_check_symbol(buf, edge[v - 1], v);
        if (v < 10) {
            t_check_symbol(buf, edge[v - 1] + 1, v + 1);
        }
    }
    CHECK(ds_qr_encode(buf, 214, &a) == 0);
    CHECK(ds_qr_encode(buf, 0, &a) == 1 && a.version == 1);
    t_check_symbol((const unsigned char *)"", 0, 1);
    for (i = 0; i < 256; i++) {
        buf[i] = (unsigned char)(255 - i);
    }
    t_check_symbol(buf, 150, 8);

    /* The join address, deterministic and pinned. The pinned hash was taken
     * after the symbol decoded with zxing-cpp and OpenCV. */
    t_check_symbol((const unsigned char *)url, (int)strlen(url), 2);
    CHECK(ds_qr_encode((const unsigned char *)url, strlen(url), &a) == 1);
    CHECK(ds_qr_encode((const unsigned char *)url, strlen(url), &b) == 1);
    CHECK(a.size == b.size && a.mask == b.mask &&
          memcmp(a.modules, b.modules, (size_t)(a.size * a.size)) == 0);
    CHECK(t_hash(&a) == 0x99A9F941ul);

    CHECK(ds_qr_dark(&a, -1, 0) == 0);
    CHECK(ds_qr_dark(&a, 0, a.size) == 0);
}
