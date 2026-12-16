/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Minimal PNG writer (RGBA, adaptive row filters, deflate with LZ77 and
 * Huffman coding) with its own CRC-32 and Adler-32. Written from the PNG
 * specification, RFC 1950 (zlib) and RFC 1951 (deflate).
 */
#include "png.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

unsigned long ds_crc32(unsigned long crc, const unsigned char *p, size_t n) {
    size_t i;
    int k;
    crc = (crc ^ 0xFFFFFFFFul) & 0xFFFFFFFFul;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (k = 0; k < 8; k++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320ul : crc >> 1;
    }
    return (crc ^ 0xFFFFFFFFul) & 0xFFFFFFFFul;
}

unsigned long ds_adler32(unsigned long adler, const unsigned char *p, size_t n) {
    unsigned long a = adler & 0xFFFF, b = (adler >> 16) & 0xFFFF;
    while (n > 0) {
        /* 5552 is the most bytes that cannot overflow 32 bits before the modulo */
        size_t chunk = n < 5552 ? n : 5552, i;
        for (i = 0; i < chunk; i++) {
            a += p[i];
            b += a;
        }
        a %= 65521ul;
        b %= 65521ul;
        p += chunk;
        n -= chunk;
    }
    return (b << 16) | a;
}

static void put_u32(ds_buf *o, unsigned long v) {
    unsigned char b[4];
    b[0] = (unsigned char)(v >> 24);
    b[1] = (unsigned char)(v >> 16);
    b[2] = (unsigned char)(v >> 8);
    b[3] = (unsigned char)v;
    ds_buf_put(o, b, 4);
}

/* Starts a chunk: length placeholder and type. Returns the offset of the
 * length field. */
static size_t chunk_begin(ds_buf *o, const char *type) {
    size_t at = o->len;
    put_u32(o, 0);
    ds_buf_put(o, type, 4);
    return at;
}

/* Fills in the length and appends the CRC over type and data. */
static void chunk_end(ds_buf *o, size_t at) {
    size_t data_len = o->len - at - 8;
    unsigned long crc = ds_crc32(0, o->data + at + 4, data_len + 4);
    o->data[at] = (unsigned char)(data_len >> 24);
    o->data[at + 1] = (unsigned char)(data_len >> 16);
    o->data[at + 2] = (unsigned char)(data_len >> 8);
    o->data[at + 3] = (unsigned char)data_len;
    put_u32(o, crc);
}

/* ---- PNG row filters (PNG spec section 9) ---- */

#define BPP 4 /* bytes per pixel: 8-bit RGBA */

static int paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Filters one row with the given type into dst and returns the sum of the
 * absolute values of the output bytes taken as signed numbers, the heuristic
 * the spec suggests for picking a filter. prev is the unfiltered row above
 * (all zeros for the first row). */
static unsigned long filter_row(int type, const unsigned char *cur, const unsigned char *prev, size_t n,
                                unsigned char *dst) {
    unsigned long sum = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        int x = cur[i];
        int a = i >= BPP ? cur[i - BPP] : 0;
        int b = prev[i];
        int c = i >= BPP ? prev[i - BPP] : 0;
        int d;
        switch (type) {
        case 1: d = x - a; break;
        case 2: d = x - b; break;
        case 3: d = x - ((a + b) >> 1); break;
        case 4: d = x - paeth(a, b, c); break;
        default: d = x; break;
        }
        dst[i] = (unsigned char)d;
        d &= 255;
        sum += (unsigned long)(d < 128 ? d : 256 - d);
    }
    return sum;
}

/* Builds the scanline stream: every row preceded by its filter type byte. */
static void filter_image(unsigned char *raw, const unsigned char *rgba, size_t row, size_t h) {
    unsigned char *cand = (unsigned char *)ds_xmalloc(row * 5);
    unsigned char *zero = (unsigned char *)ds_xcalloc(row, 1);
    size_t y;
    for (y = 0; y < h; y++) {
        const unsigned char *cur = rgba + y * row;
        const unsigned char *prev = y ? cur - row : zero;
        unsigned long best_sum = 0;
        int t, best = 0;
        for (t = 0; t < 5; t++) {
            unsigned long s = filter_row(t, cur, prev, row, cand + (size_t)t * row);
            if (t == 0 || s < best_sum) {
                best_sum = s;
                best = t;
            }
        }
        raw[y * (row + 1)] = (unsigned char)best;
        memcpy(raw + y * (row + 1) + 1, cand + (size_t)best * row, row);
    }
    free(cand);
    free(zero);
}

/* ---- deflate (RFC 1951) ---- */

#define WIN_SIZE 32768u
#define WIN_MASK (WIN_SIZE - 1)
#define HASH_SIZE 32768u
#define MIN_MATCH 3
#define MAX_MATCH 258
#define MAX_CHAIN 96        /* hash chain steps per search: bounds the time */
#define NICE_MATCH 128      /* stop searching when a match is this long */
#define LAZY_SKIP 48        /* no lazy evaluation after a match this long */
#define TOO_FAR 4096        /* 3-byte matches farther than this cost more than literals */
#define BLOCK_TOKENS 32768u /* tokens per deflate block */
#define NUM_LL 286          /* literal/length alphabet used (256 = end of block) */
#define NUM_DIST 30
#define NUM_CL 19

static const unsigned short len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const unsigned char len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short dist_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                             33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                             1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const unsigned char dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                             6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const unsigned char cl_order[NUM_CL] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

typedef struct enc {
    const unsigned char *raw;
    size_t n;
    size_t emitted;   /* input bytes covered by the tokens so far */
    size_t blk_start; /* first input byte of the current block */
    uint32_t *head;   /* hash -> most recent position + 1 (0 = none) */
    uint32_t *prev;   /* position & WIN_MASK -> previous position + 1 with the same hash */
    unsigned short *tlit;  /* literal byte, or match length */
    unsigned short *tdist; /* 0 for a literal, else match distance */
    unsigned cnt;
    unsigned long lf[NUM_LL], df[NUM_DIST];
    unsigned char len_code[MAX_MATCH + 1]; /* match length -> length code index */
    ds_buf *out;
    unsigned long acc;
    int nacc;
} enc;

static void bits_put(enc *e, unsigned long v, int n) {
    e->acc |= v << e->nacc;
    e->nacc += n;
    while (e->nacc >= 8) {
        unsigned char b = (unsigned char)(e->acc & 255);
        ds_buf_put(e->out, &b, 1);
        e->acc >>= 8;
        e->nacc -= 8;
    }
}

static void bits_align(enc *e) {
    if (e->nacc > 0) bits_put(e, 0, 8 - e->nacc);
}

static unsigned dist_code(unsigned d) {
    unsigned x = d - 1, nb = 0, t = x;
    if (x < 4) return x;
    while (t) {
        nb++;
        t >>= 1;
    }
    return 2 * (nb - 1) + ((x >> (nb - 2)) & 1);
}

/* Code lengths for the n symbols with frequencies freq, no longer than limit
 * bits. Always yields a complete code with at least two symbols, so every
 * decoder accepts it. */
static void build_lengths(const unsigned long *freq, int n, int limit, unsigned char *len) {
    unsigned long f[NUM_LL], w[2 * NUM_LL];
    int order[NUM_LL], par[2 * NUM_LL], depth[2 * NUM_LL];
    int cnt[2 * NUM_LL + 1];
    int i, j, m = 0, used = 0, li, ni, next, root, maxd = 0, pos;

    for (i = 0; i < n; i++) {
        f[i] = freq[i];
        len[i] = 0;
        if (f[i]) used++;
    }
    for (i = 0; i < n && used < 2; i++) {
        if (!f[i]) {
            f[i] = 1;
            used++;
        }
    }
    /* symbols with a non-zero frequency, least frequent first (insertion sort) */
    for (i = 0; i < n; i++) {
        if (!f[i]) continue;
        j = m++;
        while (j > 0 && f[order[j - 1]] > f[i]) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }
    /* Huffman tree with two queues: sorted leaves and the internal nodes, which
     * are produced in non-decreasing weight order. */
    for (i = 0; i < m; i++) w[i] = f[order[i]];
    li = 0;
    ni = next = m;
    for (i = 0; i + 1 < m; i++) {
        int a, b;
        a = (li < m && (ni >= next || w[li] <= w[ni])) ? li++ : ni++;
        b = (li < m && (ni >= next || w[li] <= w[ni])) ? li++ : ni++;
        w[next] = w[a] + w[b];
        par[a] = par[b] = next;
        next++;
    }
    root = next - 1;
    depth[root] = 0;
    for (i = root - 1; i >= 0; i--) depth[i] = depth[par[i]] + 1;
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < m; i++) {
        cnt[depth[i]]++;
        if (depth[i] > maxd) maxd = depth[i];
    }
    /* Shorten codes that are too long: turn two leaves at the deepest level
     * into one leaf a level up and push one shallower leaf down by one, which
     * keeps the Kraft sum exactly 1. */
    for (i = maxd; i > limit; i--) {
        while (cnt[i] > 0) {
            j = i - 2;
            while (cnt[j] == 0) j--;
            cnt[i] -= 2;
            cnt[i - 1]++;
            cnt[j + 1] += 2;
            cnt[j]--;
        }
    }
    /* most frequent symbols get the shortest codes */
    pos = m;
    for (i = 1; i <= limit; i++) {
        for (j = 0; j < cnt[i]; j++) len[order[--pos]] = (unsigned char)i;
    }
}

static unsigned rev_bits(unsigned c, int n) {
    unsigned r = 0;
    while (n-- > 0) {
        r = (r << 1) | (c & 1);
        c >>= 1;
    }
    return r;
}

/* Canonical codes for the lengths, bit-reversed because deflate packs Huffman
 * codes starting from the most significant bit into a least-significant-first
 * stream. */
static void make_codes(const unsigned char *len, int n, unsigned short *code) {
    unsigned count[16], next[16], c = 0;
    int i;
    memset(count, 0, sizeof count);
    for (i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (i = 1; i < 16; i++) {
        c = (c + count[i - 1]) << 1;
        next[i] = c;
    }
    for (i = 0; i < n; i++) code[i] = len[i] ? (unsigned short)rev_bits(next[len[i]]++, len[i]) : 0;
}

static unsigned long sum_cost(const unsigned long *f, const unsigned char *l, int n) {
    unsigned long s = 0;
    int i;
    for (i = 0; i < n; i++) s += f[i] * l[i];
    return s;
}

static void write_tokens(enc *e, const unsigned char *ll, int nl, const unsigned char *dl) {
    unsigned short lc[NUM_LL + 2], dc[NUM_DIST];
    unsigned i;
    make_codes(ll, nl, lc);
    make_codes(dl, NUM_DIST, dc);
    for (i = 0; i < e->cnt; i++) {
        unsigned v = e->tlit[i], d = e->tdist[i];
        if (!d) {
            bits_put(e, lc[v], ll[v]);
        } else {
            unsigned c = e->len_code[v], dcd = dist_code(d);
            bits_put(e, lc[257 + c], ll[257 + c]);
            if (len_extra[c]) bits_put(e, v - len_base[c], len_extra[c]);
            bits_put(e, dc[dcd], dl[dcd]);
            if (dist_extra[dcd]) bits_put(e, d - dist_base[dcd], dist_extra[dcd]);
        }
    }
    bits_put(e, lc[256], ll[256]);
}

/* Emits the pending tokens as one block, whichever of stored, fixed Huffman
 * or dynamic Huffman is smallest. */
static void flush_block(enc *e, int final) {
    unsigned char ll[NUM_LL], dl[NUM_DIST], fl[NUM_LL + 2], fd[NUM_DIST], cl[NUM_CL];
    unsigned char seq[NUM_LL + NUM_DIST], rsym[NUM_LL + NUM_DIST], rext[NUM_LL + NUM_DIST];
    unsigned long clf[NUM_CL], xbits = 0, dyn, fixed, stored, hdr;
    size_t blen = e->emitted - e->blk_start, chunks;
    int i, hlit, hdist, hclen, nr = 0, total, k;

    e->lf[256] = 1;
    build_lengths(e->lf, NUM_LL, 15, ll);
    build_lengths(e->df, NUM_DIST, 15, dl);
    for (i = 0; i < 29; i++) xbits += e->lf[257 + i] * len_extra[i];
    for (i = 0; i < NUM_DIST; i++) xbits += e->df[i] * dist_extra[i];

    /* the fixed code has 288 symbols; 286 and 287 matter for the canonical numbering */
    for (i = 0; i < NUM_LL + 2; i++) fl[i] = (unsigned char)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
    for (i = 0; i < NUM_DIST; i++) fd[i] = 5;
    fixed = 3 + sum_cost(e->lf, fl, NUM_LL) + sum_cost(e->df, fd, NUM_DIST) + xbits;

    hlit = NUM_LL;
    while (hlit > 257 && ll[hlit - 1] == 0) hlit--;
    hdist = NUM_DIST;
    while (hdist > 1 && dl[hdist - 1] == 0) hdist--;
    memcpy(seq, ll, (size_t)hlit);
    memcpy(seq + hlit, dl, (size_t)hdist);
    total = hlit + hdist;
    /* run-length code the lengths: 16 repeats the last one, 17 and 18 are zero runs */
    for (i = 0; i < total;) {
        int v = seq[i], run = 1;
        while (i + run < total && seq[i + run] == v) run++;
        i += run;
        if (v == 0) {
            while (run >= 3) {
                int t = run > 138 ? 138 : run;
                rsym[nr] = (unsigned char)(t >= 11 ? 18 : 17);
                rext[nr++] = (unsigned char)(t >= 11 ? t - 11 : t - 3);
                run -= t;
            }
        } else {
            rsym[nr] = (unsigned char)v;
            rext[nr++] = 0;
            run--;
            while (run >= 3) {
                int t = run > 6 ? 6 : run;
                rsym[nr] = 16;
                rext[nr++] = (unsigned char)(t - 3);
                run -= t;
            }
        }
        while (run-- > 0) {
            rsym[nr] = (unsigned char)v;
            rext[nr++] = 0;
        }
    }
    memset(clf, 0, sizeof clf);
    for (i = 0; i < nr; i++) clf[rsym[i]]++;
    build_lengths(clf, NUM_CL, 7, cl);
    hclen = NUM_CL;
    while (hclen > 4 && cl[cl_order[hclen - 1]] == 0) hclen--;
    hdr = 14 + 3 * (unsigned long)hclen + sum_cost(clf, cl, NUM_CL) + clf[16] * 2 + clf[17] * 3 + clf[18] * 7;
    dyn = 3 + hdr + sum_cost(e->lf, ll, NUM_LL) + sum_cost(e->df, dl, NUM_DIST) + xbits;

    chunks = (blen + 65534) / 65535;
    stored = (unsigned long)(chunks * 40 + blen * 8);

    if (stored < fixed && stored < dyn) {
        size_t pos = e->blk_start;
        while (blen > 0) {
            size_t c = blen > 65535 ? 65535 : blen;
            int last = final && c == blen;
            bits_put(e, (unsigned long)last, 1);
            bits_put(e, 0, 2);
            bits_align(e);
            bits_put(e, (unsigned long)(c & 0xFF), 8);
            bits_put(e, (unsigned long)((c >> 8) & 0xFF), 8);
            bits_put(e, (unsigned long)(~c & 0xFF), 8);
            bits_put(e, (unsigned long)((~c >> 8) & 0xFF), 8);
            ds_buf_put(e->out, e->raw + pos, c);
            pos += c;
            blen -= c;
        }
    } else if (fixed <= dyn) {
        bits_put(e, (unsigned long)final, 1);
        bits_put(e, 1, 2);
        write_tokens(e, fl, NUM_LL + 2, fd);
    } else {
        unsigned short cc[NUM_CL];
        bits_put(e, (unsigned long)final, 1);
        bits_put(e, 2, 2);
        bits_put(e, (unsigned long)(hlit - 257), 5);
        bits_put(e, (unsigned long)(hdist - 1), 5);
        bits_put(e, (unsigned long)(hclen - 4), 4);
        for (i = 0; i < hclen; i++) bits_put(e, cl[cl_order[i]], 3);
        make_codes(cl, NUM_CL, cc);
        for (i = 0; i < nr; i++) {
            bits_put(e, cc[rsym[i]], cl[rsym[i]]);
            k = rsym[i] == 16 ? 2 : rsym[i] == 17 ? 3 : rsym[i] == 18 ? 7 : 0;
            if (k) bits_put(e, rext[i], k);
        }
        write_tokens(e, ll, NUM_LL, dl);
    }

    memset(e->lf, 0, sizeof e->lf);
    memset(e->df, 0, sizeof e->df);
    e->cnt = 0;
    e->blk_start = e->emitted;
}

static void add_literal(enc *e, unsigned char b) {
    if (e->cnt == BLOCK_TOKENS) flush_block(e, 0);
    e->tlit[e->cnt] = b;
    e->tdist[e->cnt++] = 0;
    e->lf[b]++;
    e->emitted++;
}

static void add_match(enc *e, unsigned len, unsigned dist) {
    if (e->cnt == BLOCK_TOKENS) flush_block(e, 0);
    e->tlit[e->cnt] = (unsigned short)len;
    e->tdist[e->cnt++] = (unsigned short)dist;
    e->lf[257 + e->len_code[len]]++;
    e->df[dist_code(dist)]++;
    e->emitted += len;
}

static unsigned hash3(const unsigned char *p) {
    unsigned long v = (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16);
    return (unsigned)(((v * 2654435761ul) & 0xFFFFFFFFul) >> 17);
}

static void hash_insert(enc *e, size_t i) {
    unsigned h;
    if (i + MIN_MATCH > e->n) return;
    h = hash3(e->raw + i);
    e->prev[i & WIN_MASK] = e->head[h];
    e->head[h] = (uint32_t)(i + 1);
}

/* Looks for a match at i longer than beat, walking the hash chain, then
 * inserts i into the hash. Returns the length (0 if none) and the distance. */
static unsigned find_match(enc *e, size_t i, unsigned beat, unsigned chain, unsigned *dist_out) {
    const unsigned char *raw = e->raw;
    size_t maxlen = e->n - i;
    unsigned best = beat, found = 0;
    uint32_t cand;

    if (maxlen < MIN_MATCH) return 0;
    if (maxlen > MAX_MATCH) maxlen = MAX_MATCH;
    cand = e->head[hash3(raw + i)];
    while (cand && chain-- > 0 && best < maxlen) {
        size_t c = cand - 1, d = i - c, l;
        uint32_t nx;
        if (d > WIN_SIZE) break;
        if (raw[c + best] == raw[i + best] && raw[c] == raw[i]) {
            l = 0;
            while (l < maxlen && raw[c + l] == raw[i + l]) l++;
            if (l > best && !(l == MIN_MATCH && d > TOO_FAR)) {
                best = (unsigned)l;
                *dist_out = (unsigned)d;
                found = 1;
                if (l >= NICE_MATCH) break;
            }
        }
        nx = e->prev[c & WIN_MASK];
        if (nx == 0 || nx - 1 >= c) break; /* chain ended or the slot was reused */
        cand = nx;
    }
    hash_insert(e, i);
    return found ? best : 0;
}

/* Greedy-with-one-step-lookahead (lazy) LZ77 over the whole input. */
static void lz77(enc *e) {
    size_t i = 0, n = e->n, k, end;
    unsigned plen = 0, pdist = 0; /* pending match found at i - 1, not yet emitted */
    while (i < n) {
        unsigned md = 0, ml;
        ml = find_match(e, i, plen ? plen : MIN_MATCH - 1, plen ? MAX_CHAIN / 4 : MAX_CHAIN, &md);
        if (plen) {
            if (ml) {
                add_literal(e, e->raw[i - 1]);
                plen = ml;
                pdist = md;
                i++;
            } else {
                add_match(e, plen, pdist);
                end = i - 1 + plen;
                for (k = i + 1; k < end; k++) hash_insert(e, k);
                i = end;
                plen = 0;
            }
        } else if (ml >= LAZY_SKIP) {
            add_match(e, ml, md);
            end = i + ml;
            for (k = i + 1; k < end; k++) hash_insert(e, k);
            i = end;
        } else if (ml) {
            plen = ml;
            pdist = md;
            i++;
        } else {
            add_literal(e, e->raw[i]);
            i++;
        }
    }
}

/* Appends the zlib stream (RFC 1950) for raw to out. */
static void zlib_compress(ds_buf *out, const unsigned char *raw, size_t n) {
    enc e;
    int c, k;
    memset(&e, 0, sizeof e);
    e.raw = raw;
    e.n = n;
    e.out = out;
    e.head = (uint32_t *)ds_xcalloc(HASH_SIZE, sizeof(uint32_t));
    e.prev = (uint32_t *)ds_xcalloc(WIN_SIZE, sizeof(uint32_t));
    e.tlit = (unsigned short *)ds_xmalloc(BLOCK_TOKENS * sizeof(unsigned short));
    e.tdist = (unsigned short *)ds_xmalloc(BLOCK_TOKENS * sizeof(unsigned short));
    for (c = 0; c < 29; c++) {
        for (k = len_base[c]; k < len_base[c] + (1 << len_extra[c]) && k <= MAX_MATCH; k++) {
            e.len_code[k] = (unsigned char)c;
        }
    }
    e.len_code[MAX_MATCH] = 28;

    ds_buf_put(out, "\x78\x9C", 2); /* deflate, 32K window, default level, no preset dictionary */
    lz77(&e);
    flush_block(&e, 1);
    bits_align(&e);
    put_u32(out, ds_adler32(1, raw, n));

    free(e.head);
    free(e.prev);
    free(e.tlit);
    free(e.tdist);
}

void ds_png_rgba(ds_buf *out, const unsigned char *rgba, int w, int h) {
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    unsigned char *raw;
    size_t at, row, raw_len;
    unsigned char ihdr[13];

    if (w <= 0 || h <= 0) return;
    row = (size_t)w * 4;
    raw_len = (row + 1) * (size_t)h;
    raw = (unsigned char *)ds_xmalloc(raw_len);
    filter_image(raw, rgba, row, (size_t)h);

    ds_buf_put(out, sig, 8);

    ihdr[0] = (unsigned char)((unsigned long)w >> 24);
    ihdr[1] = (unsigned char)((unsigned long)w >> 16);
    ihdr[2] = (unsigned char)((unsigned long)w >> 8);
    ihdr[3] = (unsigned char)w;
    ihdr[4] = (unsigned char)((unsigned long)h >> 24);
    ihdr[5] = (unsigned char)((unsigned long)h >> 16);
    ihdr[6] = (unsigned char)((unsigned long)h >> 8);
    ihdr[7] = (unsigned char)h;
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 6;  /* colour type: RGBA */
    ihdr[10] = 0; /* deflate */
    ihdr[11] = 0; /* filter method 0 */
    ihdr[12] = 0; /* no interlace */
    at = chunk_begin(out, "IHDR");
    ds_buf_put(out, ihdr, 13);
    chunk_end(out, at);

    at = chunk_begin(out, "IDAT");
    zlib_compress(out, raw, raw_len);
    chunk_end(out, at);

    at = chunk_begin(out, "IEND");
    chunk_end(out, at);
    free(raw);
}
