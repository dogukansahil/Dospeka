/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Tests for the portable core: buffers, base64, SHA-1, HTTP, WebSocket,
 * PCM handling and the PNG writer.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/dsbuf.h"
#include "../src/core/http.h"
#include "../src/core/pcm.h"
#include "../src/core/png.h"
#include "../src/core/sha1.h"
#include "../src/core/ws.h"
#include "check.h"

static void test_buf(void) {
    ds_buf b;
    size_t i;
    ds_buf_init(&b);
    CHECK(b.len == 0 && b.data == NULL);
    ds_buf_puts(&b, "hello");
    ds_buf_put(&b, " world", 6);
    CHECK(b.len == 11 && memcmp(b.data, "hello world", 11) == 0);
    for (i = 0; i < 1000; i++) ds_buf_put(&b, "x", 1);
    CHECK(b.len == 1011 && b.cap >= 1011);
    CHECK(memcmp(b.data, "hello world", 11) == 0);
    ds_buf_consume(&b, 6);
    CHECK(b.len == 1005 && memcmp(b.data, "worldx", 6) == 0);
    ds_buf_consume(&b, 5000);
    CHECK(b.len == 0);
    ds_buf_printf(&b, "%d-%s-%05.1f", 42, "abc", 3.14159);
    CHECK(b.len == 12 && memcmp(b.data, "42-abc-003.1", 12) == 0);
    ds_buf_clear(&b);
    CHECK(b.len == 0 && b.cap > 0);
    {
        char big[3000];
        memset(big, 'a', sizeof big - 1);
        big[sizeof big - 1] = '\0';
        ds_buf_printf(&b, "%s|", big);
        CHECK(b.len == sizeof big && b.data[b.len - 1] == '|');
    }
    ds_buf_reserve(&b, 100000);
    CHECK(b.cap >= b.len + 100000);
    ds_buf_free(&b);
    CHECK(b.data == NULL && b.len == 0 && b.cap == 0);
}

static void b64(const char *in, const char *want) {
    char out[64];
    size_t n = ds_base64((const unsigned char *)in, strlen(in), out);
    CHECK(n == strlen(want));
    CHECK_STR(out, want);
}

static void test_base64(void) {
    b64("", "");
    b64("f", "Zg==");
    b64("fo", "Zm8=");
    b64("foo", "Zm9v");
    b64("foob", "Zm9vYg==");
    b64("fooba", "Zm9vYmE=");
    b64("foobar", "Zm9vYmFy");
    {
        size_t six = 6, seven = 7;
        CHECK(DS_BASE64_LEN(six) == 8 && DS_BASE64_LEN(seven) == 12);
    }
}

static void hex(const unsigned char *d, char *out) {
    int i;
    for (i = 0; i < 20; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static void test_sha1(void) {
    unsigned char d[20];
    char h[41];
    ds_sha1_ctx c;
    char piece[1000];
    int i;

    ds_sha1("abc", 3, d);
    hex(d, h);
    CHECK_STR(h, "a9993e364706816aba3e25717850c26c9cd0d89d");
    ds_sha1("", 0, d);
    hex(d, h);
    CHECK_STR(h, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    ds_sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    hex(d, h);
    CHECK_STR(h, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    ds_sha1_init(&c);
    memset(piece, 'a', sizeof piece);
    for (i = 0; i < 1000; i++) ds_sha1_update(&c, piece, sizeof piece);
    ds_sha1_final(&c, d);
    hex(d, h);
    CHECK_STR(h, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

static void test_http(void) {
    ds_http_request r;
    const char *up =
        "GET /ws?x=1&y=2 HTTP/1.1\r\n"
        "hOsT: 192.168.1.20:8765\r\n"
        "UPGRADE: WebSocket\r\n"
        "connection: keep-alive, Upgrade\r\n"
        "Sec-WebSocket-Key:   dGhlIHNhbXBsZSBub25jZQ==  \r\n"
        "SEC-WEBSOCKET-VERSION: 13\r\n"
        "\r\n";
    const char *plain = "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    const char *plain10 = "GET /icon.png HTTP/1.0\r\n\r\n";
    char *big;
    ds_buf o;
    const char *s;

    CHECK(ds_http_parse(up, strlen(up), &r) == (int)strlen(up));
    CHECK_STR(r.method, "GET");
    CHECK_STR(r.path, "/ws");
    CHECK_STR(r.ws_key, "dGhlIHNhbXBsZSBub25jZQ==");
    CHECK(r.ws_version == 13);
    CHECK(r.upgrade_websocket == 1);
    CHECK(r.keep_alive == 1);

    CHECK(ds_http_parse(plain, strlen(plain), &r) == (int)strlen(plain));
    CHECK_STR(r.path, "/");
    CHECK(r.upgrade_websocket == 0 && r.keep_alive == 0 && r.ws_key[0] == '\0' && r.ws_version == 0);
    CHECK(ds_http_parse(plain10, strlen(plain10), &r) > 0);
    CHECK(r.keep_alive == 0);

    CHECK(ds_http_parse(up, strlen(up) - 2, &r) == 0);
    CHECK(ds_http_parse("GET / HT", 8, &r) == 0);
    CHECK(ds_http_parse("", 0, &r) == 0);
    CHECK(ds_http_parse("garbage\r\n\r\n", 11, &r) == -1);
    CHECK(ds_http_parse("GET / HTTP/1.1\r\nbad header line\r\n\r\n", 35, &r) == -1);
    CHECK(ds_http_parse("GET / SPDY/3\r\n\r\n", 16, &r) == -1);

    big = malloc(DS_HTTP_MAX_HEAD + 100);
    memset(big, 'a', DS_HTTP_MAX_HEAD + 100);
    memcpy(big, "GET / HTTP/1.1\r\nX: ", 19);
    CHECK(ds_http_parse(big, DS_HTTP_MAX_HEAD + 100, &r) == -2);
    memcpy(big + DS_HTTP_MAX_HEAD + 96, "\r\n\r\n", 4);
    CHECK(ds_http_parse(big, DS_HTTP_MAX_HEAD + 100, &r) == -2);
    free(big);

    ds_buf_init(&o);
    ds_http_response(&o, 404, "text/plain", "nope", 4, "X-Test: 1\r\n");
    ds_buf_put(&o, "", 1);
    s = (const char *)o.data;
    CHECK(strncmp(s, "HTTP/1.1 404 Not Found\r\n", 24) == 0);
    CHECK(strstr(s, "Content-Type: text/plain\r\n") != NULL);
    CHECK(strstr(s, "Content-Length: 4\r\n") != NULL);
    CHECK(strstr(s, "Cache-Control: no-store\r\n") != NULL);
    CHECK(strstr(s, "X-Content-Type-Options: nosniff\r\n") != NULL);
    CHECK(strstr(s, "X-Test: 1\r\n") != NULL);
    CHECK(strstr(s, "\r\n\r\nnope") != NULL);
    ds_buf_free(&o);

    ds_buf_init(&o);
    ds_http_response(&o, 200, NULL, "", 0, NULL);
    ds_buf_put(&o, "", 1);
    CHECK(strstr((const char *)o.data, "Content-Type:") == NULL);
    CHECK(strstr((const char *)o.data, "Content-Length: 0\r\n") != NULL);
    ds_buf_free(&o);
    CHECK_STR(ds_http_reason(200), "OK");
    CHECK_STR(ds_http_reason(431), "Request Header Fields Too Large");
}

static size_t frame_header_len(size_t payload) {
    ds_buf o;
    unsigned char *p = calloc(payload ? payload : 1, 1);
    size_t hl;
    ds_buf_init(&o);
    ds_ws_frame(&o, DS_WS_BINARY, p, payload);
    hl = o.len - payload;
    CHECK(o.data[0] == 0x82);
    if (payload < 126) {
        CHECK(o.data[1] == payload);
    } else if (payload < 65536) {
        CHECK(o.data[1] == 126 && ((size_t)o.data[2] << 8 | o.data[3]) == payload);
    } else {
        CHECK(o.data[1] == 127 && o.data[2] == 0 && o.data[7] == 1 && o.data[8] == 0 && o.data[9] == 0);
    }
    ds_buf_free(&o);
    free(p);
    return hl;
}

/* Builds a masked client frame the way a browser does. */
static size_t make_client(unsigned char *out, int b0, const unsigned char *pl, size_t n, int masked) {
    static const unsigned char key[4] = {0x37, 0xFA, 0x21, 0x3D};
    size_t o = 0, i;
    out[o++] = (unsigned char)b0;
    if (n < 126) {
        out[o++] = (unsigned char)((masked ? 0x80 : 0) | n);
    } else {
        out[o++] = (unsigned char)((masked ? 0x80 : 0) | 126);
        out[o++] = (unsigned char)(n >> 8);
        out[o++] = (unsigned char)n;
    }
    if (masked) {
        memcpy(out + o, key, 4);
        o += 4;
    }
    for (i = 0; i < n; i++) out[o + i] = masked ? (unsigned char)(pl[i] ^ key[i & 3]) : pl[i];
    return o + n;
}

static void test_ws(void) {
    char acc[29];
    ds_buf o;
    ds_ws_frame_info f;
    unsigned char fr[8192];
    size_t n;
    long r;

    ds_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==", acc);
    CHECK_STR(acc, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    ds_buf_init(&o);
    ds_ws_handshake_response(&o, "dGhlIHNhbXBsZSBub25jZQ==");
    ds_buf_put(&o, "", 1);
    CHECK(strncmp((const char *)o.data, "HTTP/1.1 101 Switching Protocols\r\n", 34) == 0);
    CHECK(strstr((const char *)o.data, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n") != NULL);
    CHECK(strstr((const char *)o.data, "Upgrade: websocket\r\n") != NULL);
    ds_buf_free(&o);

    CHECK(frame_header_len(0) == 2);
    CHECK(frame_header_len(125) == 2);
    CHECK(frame_header_len(126) == 4);
    CHECK(frame_header_len(65535) == 4);
    CHECK(frame_header_len(65536) == 10);

    ds_buf_init(&o);
    ds_ws_close_frame(&o, 1000, "bye");
    CHECK(o.len == 7 && o.data[0] == 0x88 && o.data[1] == 5 && o.data[2] == 0x03 && o.data[3] == 0xE8 &&
          memcmp(o.data + 4, "bye", 3) == 0);
    ds_buf_clear(&o);
    ds_ws_close_frame(&o, 1001, NULL);
    CHECK(o.len == 4 && o.data[1] == 2);
    ds_buf_free(&o);

    /* masked text frame */
    n = make_client(fr, 0x81, (const unsigned char *)"hello", 5, 1);
    r = ds_ws_parse(fr, n, &f);
    CHECK(r == (long)n);
    CHECK(f.fin == 1 && f.opcode == DS_WS_TEXT && f.header_len == 6 && f.payload_len == 5);
    CHECK(memcmp(f.payload, "hello", 5) == 0);

    /* partial: every proper prefix needs more bytes */
    n = make_client(fr, 0x81, (const unsigned char *)"hello", 5, 1);
    CHECK(ds_ws_parse(fr, 0, &f) == 0);
    CHECK(ds_ws_parse(fr, 1, &f) == 0);
    CHECK(ds_ws_parse(fr, 5, &f) == 0);
    CHECK(ds_ws_parse(fr, n - 1, &f) == 0);
    CHECK(fr[6] != 'h'); /* a partial parse leaves the bytes masked */

    /* extended 16-bit length */
    {
        unsigned char pl[300];
        memset(pl, 'z', sizeof pl);
        n = make_client(fr, 0x82, pl, sizeof pl, 1);
        r = ds_ws_parse(fr, n, &f);
        CHECK(r == (long)n && f.header_len == 8 && f.payload_len == 300 && f.payload[299] == 'z');
    }

    /* two frames back to back: parse returns the size of the first only */
    n = make_client(fr, 0x89, (const unsigned char *)"p", 1, 1);
    make_client(fr + n, 0x81, (const unsigned char *)"q", 1, 1);
    r = ds_ws_parse(fr, n + 7, &f);
    CHECK(r == (long)n && f.opcode == DS_WS_PING);

    /* unmasked */
    n = make_client(fr, 0x81, (const unsigned char *)"hello", 5, 0);
    CHECK(ds_ws_parse(fr, n, &f) == -1);
    /* fragmented ping */
    n = make_client(fr, 0x09, (const unsigned char *)"x", 1, 1);
    CHECK(ds_ws_parse(fr, n, &f) == -1);
    /* reserved bit and reserved opcode */
    n = make_client(fr, 0xC1, (const unsigned char *)"x", 1, 1);
    CHECK(ds_ws_parse(fr, n, &f) == -1);
    n = make_client(fr, 0x83, (const unsigned char *)"x", 1, 1);
    CHECK(ds_ws_parse(fr, n, &f) == -1);
    /* too large: refused from the header alone */
    {
        unsigned char pl[5000];
        memset(pl, 0, sizeof pl);
        n = make_client(fr, 0x82, pl, sizeof pl, 1);
        CHECK(ds_ws_parse(fr, 8, &f) == -1);
        CHECK(ds_ws_parse(fr, n, &f) == -1);
        /* control frame over 125 bytes */
        n = make_client(fr, 0x88, pl, 126, 1);
        CHECK(ds_ws_parse(fr, n, &f) == -1);
        /* exactly the maximum is fine */
        n = make_client(fr, 0x82, pl, DS_WS_MAX_CLIENT_PAYLOAD, 1);
        CHECK(ds_ws_parse(fr, n, &f) == (long)n);
    }
    /* 64-bit length with the top bit set */
    {
        unsigned char h[14] = {0x82, 0xFF, 0x80, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
        CHECK(ds_ws_parse(h, sizeof h, &f) == -1);
    }
}

static int wire_s16(const unsigned char *o, int idx) {
    return (int16_t)(o[2 * idx] | (o[2 * idx + 1] << 8));
}

static void test_pcm(void) {
    unsigned char out[64];
    float mono[3] = {0.5f, -0.5f, 0.0f};
    float st[4] = {0.25f, -0.25f, 1.0f, -1.0f};
    float clamp[4] = {1.5f, -1.5f, 1.0f, -1.0f};
    float s51[6] = {0.0f, 0.0f, 1.0f, 1.0f, 0.5f, 0.0f};
    float s51b[6] = {0.5f, -0.5f, 0.0f, 0.9f, 0.0f, 0.0f};
    float sig[4] = {0.5f, -0.5f, 0.5f, -0.5f};
    float buf[2 * 4000];
    ds_tone t;
    size_t i, got, total = 0;
    float peak = 0.0f;

    CHECK(ds_chunk_frames(48000) == 960);
    CHECK(ds_chunk_frames(44100) == 882);

    CHECK(ds_pcm_to_wire(mono, 3, 1, out) == 12);
    CHECK(wire_s16(out, 0) == 16384 && wire_s16(out, 1) == 16384);
    CHECK(wire_s16(out, 2) == -16384 && wire_s16(out, 3) == -16384);
    CHECK(wire_s16(out, 4) == 0 && wire_s16(out, 5) == 0);

    CHECK(ds_pcm_to_wire(st, 2, 2, out) == 8);
    CHECK(wire_s16(out, 0) == 8192 && wire_s16(out, 1) == -8192);
    CHECK(wire_s16(out, 2) == 32767 && wire_s16(out, 3) == -32768);

    ds_pcm_to_wire(clamp, 2, 2, out);
    CHECK(wire_s16(out, 0) == 32767 && wire_s16(out, 1) == -32768);
    CHECK(wire_s16(out, 2) == 32767 && wire_s16(out, 3) == -32768);

    /* little-endian: 0.5 -> 0x4000 -> bytes 00 40; -0.5 -> 0xC000 -> 00 C0 */
    ds_pcm_to_wire(mono, 2, 1, out);
    CHECK(out[0] == 0x00 && out[1] == 0x40 && out[2] == 0x00 && out[3] == 0x40);
    CHECK(out[4] == 0x00 && out[5] == 0xC0);

    /* 5.1: only centre (1.0) and rear-left (0.5) are on the left; LFE is dropped */
    ds_pcm_to_wire(s51, 1, 6, out);
    CHECK(fabs(wire_s16(out, 0) - 32768.0 * 0.70710678 * 1.5) < 2 || wire_s16(out, 0) == 32767);
    CHECK(fabs(wire_s16(out, 1) - 32768.0 * 0.70710678) < 2);
    ds_pcm_to_wire(s51b, 1, 6, out);
    CHECK(wire_s16(out, 0) == 16384 && wire_s16(out, 1) == -16384);

    CHECK(fabs(ds_pcm_rms(sig, 4) - 0.5) < 1e-6);
    CHECK(ds_pcm_rms(sig, 0) == 0.0f);
    CHECK(ds_dbfs(0.0) == -100.0);
    CHECK(fabs(ds_dbfs(1.0)) < 1e-9);
    CHECK(fabs(ds_dbfs(0.5) + 6.0206) < 1e-3);
    CHECK(ds_dbfs(1e-9) == -100.0);
    CHECK(ds_meter_pos(-60.0) == 0.0 && ds_meter_pos(-100.0) == 0.0);
    CHECK(fabs(ds_meter_pos(-30.0) - 0.5) < 1e-12);
    CHECK(ds_meter_pos(0.0) == 1.0 && ds_meter_pos(6.0) == 1.0);

    ds_tone_init(&t, 48000, 440.0, 0.5, 0.5);
    CHECK(t.total_frames == 24000);
    while ((got = ds_tone_fill(&t, buf, 4000)) > 0) {
        if (total == 0) CHECK(fabs(buf[0]) < 1e-4 && fabs(buf[1]) < 1e-4);
        for (i = 0; i < got; i++) {
            float a = fabsf(buf[2 * i]);
            if (a > peak) peak = a;
        }
        total += got;
        if (total == 24000) CHECK(fabs(buf[2 * (got - 1)]) < 1e-4);
    }
    CHECK(total == 24000);
    CHECK(peak > 0.49f && peak <= 0.5f + 1e-6f);
    CHECK(ds_tone_fill(&t, buf, 10) == 0);
}

static unsigned long be32(const unsigned char *p) {
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3];
}

/* Walks the chunk list and checks every CRC. Returns the chunk count. */
static int walk_chunks(const ds_buf *b, size_t *idat_at, size_t *idat_len) {
    size_t pos = 8;
    int n = 0;
    while (pos + 12 <= b->len) {
        unsigned long len = be32(b->data + pos);
        unsigned long crc;
        if (pos + 12 + len > b->len) return -1;
        crc = ds_crc32(0, b->data + pos + 4, len + 4);
        if (crc != be32(b->data + pos + 8 + len)) return -1;
        if (memcmp(b->data + pos + 4, "IDAT", 4) == 0) {
            *idat_at = pos + 8;
            *idat_len = len;
        }
        pos += 12 + len;
        n++;
    }
    return pos == b->len ? n : -1;
}

/* ---- A small inflate decoder, independent of the encoder, for the round trip.
 * It reads one bit at a time and decodes canonical Huffman codes length by
 * length; slow but simple. ---- */

typedef struct t_huff {
    unsigned short count[16];
    unsigned short sym[320];
} t_huff;

typedef struct t_inf {
    const unsigned char *in;
    size_t bits;     /* total bits available */
    size_t bitpos;   /* next bit to read */
    unsigned char *out;
    size_t cap, len;
    int err;
} t_inf;

static int t_block_kinds[3]; /* how many stored, fixed and dynamic blocks were decoded */

static unsigned t_getbits(t_inf *s, int n) {
    unsigned v = 0;
    int i;
    for (i = 0; i < n; i++) {
        if (s->bitpos >= s->bits) {
            s->err = 1;
            return 0;
        }
        v |= (unsigned)((s->in[s->bitpos >> 3] >> (s->bitpos & 7)) & 1) << i;
        s->bitpos++;
    }
    return v;
}

static void t_huff_build(t_huff *h, const unsigned char *len, int n) {
    unsigned short offs[16];
    int i;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (i = 1; i < 15; i++) offs[i + 1] = (unsigned short)(offs[i] + h->count[i]);
    for (i = 0; i < n; i++) {
        if (len[i]) h->sym[offs[len[i]]++] = (unsigned short)i;
    }
}

static int t_decode(t_inf *s, const t_huff *h) {
    int code = 0, first = 0, index = 0, l;
    for (l = 1; l <= 15; l++) {
        int c;
        code |= (int)t_getbits(s, 1);
        if (s->err) return -1;
        c = h->count[l];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c;
        first += c;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static void t_put(t_inf *s, unsigned char b) {
    if (s->len >= s->cap) {
        s->err = 1;
        return;
    }
    s->out[s->len++] = b;
}

static void t_codes(t_inf *s, const t_huff *lit, const t_huff *dist) {
    static const unsigned short lb[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const unsigned short le[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const unsigned short db[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,    25,
                                          33,   49,   65,   97,   129,  193,   257,   385,   513,   769,
                                          1025, 1537, 2049, 3073, 4097, 6145,  8193,  12289, 16385, 24577};
    static const unsigned short de[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                          6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    while (!s->err) {
        int sym = t_decode(s, lit);
        if (sym < 0) return;
        if (sym < 256) {
            t_put(s, (unsigned char)sym);
        } else if (sym == 256) {
            return;
        } else {
            size_t len, d, i;
            int ds;
            sym -= 257;
            if (sym >= 29) {
                s->err = 1;
                return;
            }
            len = lb[sym] + t_getbits(s, le[sym]);
            ds = t_decode(s, dist);
            if (ds < 0 || ds >= 30) {
                s->err = 1;
                return;
            }
            d = db[ds] + t_getbits(s, de[ds]);
            if (s->err || d > s->len) {
                s->err = 1;
                return;
            }
            for (i = 0; i < len; i++) t_put(s, s->out[s->len - d]);
        }
    }
}

static void t_dynamic(t_inf *s) {
    static const unsigned char order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    unsigned char lens[320];
    unsigned char cl[19];
    t_huff clh, lit, dist;
    int nlen, ndist, ncl, i = 0;
    memset(cl, 0, sizeof cl);
    memset(lens, 0, sizeof lens);
    nlen = (int)t_getbits(s, 5) + 257;
    ndist = (int)t_getbits(s, 5) + 1;
    ncl = (int)t_getbits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) {
        s->err = 1;
        return;
    }
    for (i = 0; i < ncl; i++) cl[order[i]] = (unsigned char)t_getbits(s, 3);
    t_huff_build(&clh, cl, 19);
    for (i = 0; i < nlen + ndist && !s->err;) {
        int sym = t_decode(s, &clh), rep = 1, val = 0;
        if (sym < 0) return;
        if (sym < 16) {
            val = sym;
        } else if (sym == 16) {
            if (i == 0) {
                s->err = 1;
                return;
            }
            val = lens[i - 1];
            rep = 3 + (int)t_getbits(s, 2);
        } else if (sym == 17) {
            rep = 3 + (int)t_getbits(s, 3);
        } else {
            rep = 11 + (int)t_getbits(s, 7);
        }
        if (i + rep > nlen + ndist) {
            s->err = 1;
            return;
        }
        while (rep--) lens[i++] = (unsigned char)val;
    }
    if (s->err) return;
    t_huff_build(&lit, lens, nlen);
    t_huff_build(&dist, lens + nlen, ndist);
    t_codes(s, &lit, &dist);
}

/* Decodes a raw deflate stream. Returns the output length or (size_t)-1. */
static size_t t_inflate(const unsigned char *in, size_t n, unsigned char *out, size_t cap, size_t *used) {
    t_inf s;
    int final;
    s.in = in;
    s.bits = n * 8;
    s.bitpos = 0;
    s.out = out;
    s.cap = cap;
    s.len = 0;
    s.err = 0;
    do {
        unsigned type;
        final = (int)t_getbits(&s, 1);
        type = t_getbits(&s, 2);
        if (s.err || type > 2) return (size_t)-1;
        t_block_kinds[type]++;
        if (type == 0) {
            size_t len, nlen, i;
            s.bitpos = (s.bitpos + 7) & ~(size_t)7;
            len = t_getbits(&s, 16);
            nlen = t_getbits(&s, 16);
            if (s.err || (len ^ nlen) != 0xFFFF) return (size_t)-1;
            for (i = 0; i < len && !s.err; i++) t_put(&s, (unsigned char)t_getbits(&s, 8));
        } else if (type == 1) {
            unsigned char l[288], d[30];
            t_huff lit, dist;
            int i;
            for (i = 0; i < 288; i++) l[i] = (unsigned char)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            for (i = 0; i < 30; i++) d[i] = 5;
            t_huff_build(&lit, l, 288);
            t_huff_build(&dist, d, 30);
            t_codes(&s, &lit, &dist);
        } else {
            t_dynamic(&s);
        }
        if (s.err) return (size_t)-1;
    } while (!final);
    *used = (s.bitpos + 7) / 8;
    return s.len;
}

static int t_paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

/* Undoes the PNG row filters in place; returns 0 on an unknown filter. */
static int t_unfilter(unsigned char *raw, int w, int h) {
    size_t row = (size_t)w * 4, y, i;
    for (y = 0; y < (size_t)h; y++) {
        unsigned char *r = raw + y * (row + 1);
        unsigned char *p = y ? r - (row + 1) : NULL;
        int f = r[0];
        r++;
        if (p) p++;
        if (f > 4) return 0;
        for (i = 0; i < row; i++) {
            int a = i >= 4 ? r[i - 4] : 0, b = p ? p[i] : 0, c = (p && i >= 4) ? p[i - 4] : 0;
            int pred = f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : f == 4 ? t_paeth(a, b, c) : 0;
            r[i] = (unsigned char)(r[i] + pred);
        }
    }
    return 1;
}

/* Encodes px, then checks the structure, inflates the data, unfilters it and
 * compares with the input. Returns the PNG size (0 if a check failed). */
static size_t png_roundtrip(const unsigned char *px, int w, int h) {
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    ds_buf o;
    size_t at = 0, len = 0, row = (size_t)w * 4, raw_len = (row + 1) * (size_t)h, got, used = 0, y, size;
    unsigned char *raw;
    int ok = 1;

    ds_buf_init(&o);
    ds_png_rgba(&o, px, w, h);
    size = o.len;
    CHECK(memcmp(o.data, sig, 8) == 0);
    CHECK(be32(o.data + 8) == 13 && memcmp(o.data + 12, "IHDR", 4) == 0);
    CHECK(be32(o.data + 16) == (unsigned long)w && be32(o.data + 20) == (unsigned long)h);
    CHECK(o.data[24] == 8 && o.data[25] == 6 && o.data[26] == 0 && o.data[27] == 0 && o.data[28] == 0);
    CHECK(walk_chunks(&o, &at, &len) == 3);
    CHECK(be32(o.data + o.len - 12) == 0 && memcmp(o.data + o.len - 8, "IEND", 4) == 0);
    CHECK(be32(o.data + o.len - 4) == 0xAE426082ul);

    /* zlib header: deflate with a 32K window, valid check bits, no dictionary */
    CHECK(o.data[at] == 0x78 && ((o.data[at] << 8) | o.data[at + 1]) % 31 == 0 && !(o.data[at + 1] & 0x20));
    raw = (unsigned char *)malloc(raw_len + 1);
    got = t_inflate(o.data + at + 2, len - 2, raw, raw_len, &used);
    CHECK(got == raw_len);
    if (got != raw_len) {
        free(raw);
        ds_buf_free(&o);
        return 0;
    }
    CHECK(used + 4 + 2 == len); /* the deflate stream ends right before the Adler-32 */
    CHECK(be32(o.data + at + 2 + used) == ds_adler32(1, raw, raw_len));
    CHECK(t_unfilter(raw, w, h));
    for (y = 0; y < (size_t)h; y++) {
        if (memcmp(raw + y * (row + 1) + 1, px + y * row, row) != 0) ok = 0;
    }
    CHECK(ok);
    free(raw);
    ds_buf_free(&o);
    return ok ? size : 0;
}

static unsigned long t_rng = 12345;
static unsigned t_rand(void) {
    t_rng ^= t_rng << 13 & 0xFFFFFFFFul;
    t_rng ^= t_rng >> 17;
    t_rng ^= t_rng << 5 & 0xFFFFFFFFul;
    t_rng &= 0xFFFFFFFFul;
    return (unsigned)t_rng;
}

static void test_png(void) {
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    ds_buf o;
    unsigned char *img;
    size_t at = 0, len = 0, i, sz;
    int w, h, x, y;

    CHECK(ds_crc32(0, (const unsigned char *)"123456789", 9) == 0xCBF43926ul);
    CHECK(ds_crc32(0, (const unsigned char *)"", 0) == 0);
    CHECK(ds_adler32(1, (const unsigned char *)"Wikipedia", 9) == 0x11E60398ul);
    CHECK(ds_adler32(1, (const unsigned char *)"", 0) == 1);
    {
        /* incremental CRC gives the same answer as one call */
        unsigned long c = ds_crc32(0, (const unsigned char *)"1234", 4);
        c = ds_crc32(c, (const unsigned char *)"56789", 5);
        CHECK(c == 0xCBF43926ul);
    }

    /* tiny image: 2x1, exact structure */
    {
        unsigned char px[8] = {255, 0, 0, 255, 0, 255, 0, 128};
        ds_buf_init(&o);
        ds_png_rgba(&o, px, 2, 1);
        CHECK(memcmp(o.data, sig, 8) == 0);
        CHECK(be32(o.data + 8) == 13 && memcmp(o.data + 12, "IHDR", 4) == 0);
        CHECK(be32(o.data + 16) == 2 && be32(o.data + 20) == 1);
        CHECK(walk_chunks(&o, &at, &len) == 3);
        CHECK(be32(o.data + o.len - 4) == 0xAE426082ul);
        ds_buf_free(&o);
        CHECK(png_roundtrip(px, 2, 1) > 0);
    }

    /* 1x1 */
    {
        unsigned char px[4] = {1, 2, 3, 4};
        CHECK(png_roundtrip(px, 1, 1) > 0);
    }

    /* 1 pixel wide and 1 pixel tall strips */
    img = (unsigned char *)malloc(500 * 4);
    for (i = 0; i < 500 * 4; i++) img[i] = (unsigned char)(i / 8);
    CHECK(png_roundtrip(img, 1, 500) > 0);
    CHECK(png_roundtrip(img, 500, 1) > 0);
    free(img);

    /* 300x300 gradient with noise: exercises dynamic Huffman and several filters */
    w = h = 300;
    img = (unsigned char *)malloc((size_t)w * h * 4);
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            unsigned char *p = img + ((size_t)y * w + x) * 4;
            p[0] = (unsigned char)(x * 255 / w + (t_rand() & 3));
            p[1] = (unsigned char)(y * 255 / h + (t_rand() & 3));
            p[2] = (unsigned char)((x + y) / 3);
            p[3] = 255;
        }
    }
    sz = png_roundtrip(img, w, h);
    CHECK(sz > 0 && sz < (size_t)w * h * 4 / 2);
    free(img);

    /* random noise: incompressible, must stay correct and close to stored size */
    w = h = 300;
    img = (unsigned char *)malloc((size_t)w * h * 4);
    for (i = 0; i < (size_t)w * h * 4; i++) img[i] = (unsigned char)(t_rand() >> 7);
    sz = png_roundtrip(img, w, h);
    CHECK(sz > 0 && sz < (size_t)w * h * 4 + (size_t)w * h * 4 / 50 + 1000);
    free(img);

    /* flat colour: long matches, a single symbol dominates */
    w = h = 128;
    img = (unsigned char *)malloc((size_t)w * h * 4);
    for (i = 0; i < (size_t)w * h; i++) {
        img[i * 4] = 51;
        img[i * 4 + 1] = 120;
        img[i * 4 + 2] = 245;
        img[i * 4 + 3] = 255;
    }
    sz = png_roundtrip(img, w, h);
    CHECK(sz > 0 && sz < 600);
    free(img);

    /* synthetic icon-like shapes: gradient background, antialiased disc, bars, transparent corners */
    w = h = 256;
    img = (unsigned char *)malloc((size_t)w * h * 4);
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            unsigned char *p = img + ((size_t)y * w + x) * 4;
            double dx = x - 127.5, dy = y - 127.5, d = sqrt(dx * dx + dy * dy), cov;
            p[0] = (unsigned char)(51 - y * 23 / h);
            p[1] = (unsigned char)(120 - y * 43 / h);
            p[2] = (unsigned char)(245 - y * 46 / h);
            p[3] = (x < 20 && y < 20) ? 0 : 255;
            cov = 100.5 - d;
            if (cov > 1) cov = 1;
            if (cov > 0) {
                p[0] = (unsigned char)(p[0] + (255 - p[0]) * cov);
                p[1] = (unsigned char)(p[1] + (255 - p[1]) * cov);
                p[2] = (unsigned char)(p[2] + (255 - p[2]) * cov);
            }
            if (x > 100 && x < 110 && y > 90 && y < 160) p[0] = p[1] = p[2] = 20;
        }
    }
    sz = png_roundtrip(img, w, h);
    CHECK(sz > 0 && sz < (size_t)w * h * 4 / 8);
    free(img);

    /* the block types: the images above must have used stored (noise) and dynamic (shapes) blocks */
    CHECK(t_block_kinds[0] > 0);
    CHECK(t_block_kinds[2] > 0);
}

void test_core(void) {
    test_buf();
    test_base64();
    test_sha1();
    test_http();
    test_ws();
    test_pcm();
    test_png();
}
