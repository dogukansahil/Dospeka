/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Engine tests: the server over real sockets on 127.0.0.1 (page, icon,
 * errors, WebSocket handshake, config, chunking, silence, tone, close),
 * plus the small OS and network interface helpers. Every receive has a
 * timeout, so a broken server fails the checks instead of hanging.
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET tsock;
#define TBAD INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int tsock;
#define TBAD (-1)
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "core/dsbuf.h"
#include "core/pcm.h"
#include "engine/netif.h"
#include "engine/os.h"
#include "engine/server.h"

static void tclose(tsock s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static tsock tconnect(int port) {
    struct sockaddr_in a;
    tsock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == TBAD) return TBAD;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        tclose(s);
        return TBAD;
    }
    return s;
}

static void tsend(tsock s, const void *p, size_t n) {
    const char *c = p;
    while (n > 0) {
        int k = (int)send(s, c, (int)n, 0);
        if (k <= 0) return;
        c += k;
        n -= (size_t)k;
    }
}

/* Receives what is there within timeout_ms; returns bytes, 0 on end of
 * stream, -1 on timeout or error. */
static long trecv(tsock s, unsigned char *p, size_t n, int timeout_ms) {
    fd_set rd;
    struct timeval tv;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (select((int)s + 1, &rd, NULL, NULL, &tv) <= 0) return -1;
    return (long)recv(s, (char *)p, (int)n, 0);
}

/* Reads into b until it holds at least want bytes; 0 on timeout or close. */
static int fill(tsock s, ds_buf *b, size_t want, int timeout_ms) {
    uint64_t end = ds_now_ms() + (uint64_t)timeout_ms;
    unsigned char tmp[8192];
    while (b->len < want) {
        uint64_t now = ds_now_ms();
        long n;
        if (now >= end) return 0;
        n = trecv(s, tmp, sizeof tmp, (int)(end - now));
        if (n <= 0) return 0;
        ds_buf_put(b, tmp, (size_t)n);
    }
    return 1;
}

static const char *find_bytes(const ds_buf *b, const char *needle) {
    size_t n = strlen(needle), i;
    if (b->len < n) return NULL;
    for (i = 0; i + n <= b->len; i++) {
        if (memcmp(b->data + i, needle, n) == 0) return (const char *)b->data + i;
    }
    return NULL;
}

typedef struct http_reply {
    int status;
    char head[4096];
    ds_buf body;
} http_reply;

/* Sends a request on a new connection and reads one response. */
static int http_request(int port, const char *request, http_reply *r) {
    tsock s = tconnect(port);
    ds_buf b;
    const char *end, *cl;
    size_t head_len, body_len = 0;
    int ok = 0, is_head = strncmp(request, "HEAD ", 5) == 0;
    memset(r, 0, sizeof *r);
    ds_buf_init(&r->body);
    if (s == TBAD) return 0;
    ds_buf_init(&b);
    tsend(s, request, strlen(request));
    for (;;) {
        unsigned char tmp[8192];
        long n;
        ds_buf_put(&b, "", 1);
        b.len--;
        end = strstr((const char *)b.data, "\r\n\r\n");
        if (end) break;
        n = trecv(s, tmp, sizeof tmp, 2000);
        if (n <= 0) goto done;
        ds_buf_put(&b, tmp, (size_t)n);
    }
    head_len = (size_t)(end - (const char *)b.data) + 4;
    memcpy(r->head, b.data, head_len < sizeof r->head ? head_len : sizeof r->head - 1);
    r->status = atoi(r->head + 9);
    cl = strstr(r->head, "Content-Length: ");
    if (cl && !is_head) body_len = (size_t)strtoul(cl + 16, NULL, 10);
    if (!fill(s, &b, head_len + body_len, 2000)) goto done;
    ds_buf_put(&r->body, b.data + head_len, body_len);
    if (is_head) {
        /* Nothing may follow the head: the server closes, or stays quiet. */
        unsigned char tmp[16];
        long n = trecv(s, tmp, sizeof tmp, 200);
        ok = b.len == head_len && n <= 0;
    } else {
        ok = 1;
    }
done:
    ds_buf_free(&b);
    tclose(s);
    return ok;
}

/* --- WebSocket client side --------------------------------------------- */

typedef struct wsc {
    tsock s;
    ds_buf in;
} wsc;

typedef struct wsmsg {
    int opcode;
    ds_buf data;
} wsmsg;

static int ws_open(wsc *c, int port, char *head, size_t headn) {
    static const char req[] =
        "GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    uint64_t end = ds_now_ms() + 2000;
    ds_buf_init(&c->in);
    c->s = tconnect(port);
    if (c->s == TBAD) return 0;
    tsend(c->s, req, sizeof req - 1);
    while (ds_now_ms() < end) {
        unsigned char tmp[4096];
        const char *e;
        long n = trecv(c->s, tmp, sizeof tmp, 200);
        if (n == 0) return 0;
        if (n > 0) ds_buf_put(&c->in, tmp, (size_t)n);
        ds_buf_put(&c->in, "", 1);
        c->in.len--;
        e = strstr((const char *)c->in.data, "\r\n\r\n");
        if (e) {
            size_t hl = (size_t)(e - (const char *)c->in.data) + 4;
            size_t copy = hl < headn ? hl : headn - 1;
            memcpy(head, c->in.data, copy);
            head[copy] = '\0';
            ds_buf_consume(&c->in, hl);
            return 1;
        }
    }
    return 0;
}

static void ws_close_socket(wsc *c) {
    if (c->s != TBAD) tclose(c->s);
    c->s = TBAD;
    ds_buf_free(&c->in);
}

/* Reads the next server frame (unmasked) within timeout_ms. */
static int ws_read(wsc *c, wsmsg *m, int timeout_ms) {
    uint64_t end = ds_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        unsigned char *b = c->in.data;
        size_t hl = 2, plen;
        if (c->in.len >= 2) {
            plen = b[1] & 0x7F;
            if (plen == 126) {
                hl = 4;
                if (c->in.len >= 4) plen = ((size_t)b[2] << 8) | b[3];
            } else if (plen == 127) {
                int i;
                hl = 10;
                if (c->in.len >= 10)
                    for (plen = 0, i = 2; i < 10; i++) plen = (plen << 8) | b[i];
            }
            if (c->in.len >= hl && c->in.len >= hl + plen) {
                m->opcode = b[0] & 0x0F;
                ds_buf_clear(&m->data);
                ds_buf_put(&m->data, b + hl, plen);
                ds_buf_consume(&c->in, hl + plen);
                return 1;
            }
        }
        {
            unsigned char tmp[16384];
            uint64_t now = ds_now_ms();
            long n;
            if (now >= end) return 0;
            n = trecv(c->s, tmp, sizeof tmp, (int)(end - now));
            if (n <= 0) return 0;
            ds_buf_put(&c->in, tmp, (size_t)n);
        }
    }
}

/* Skips frames until one with the opcode arrives. */
static int ws_read_op(wsc *c, wsmsg *m, int opcode, int timeout_ms) {
    uint64_t end = ds_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t now = ds_now_ms();
        if (now >= end || !ws_read(c, m, (int)(end - now))) return 0;
        if (m->opcode == opcode) return 1;
    }
}

static void ws_send(wsc *c, int opcode, const unsigned char *p, size_t n) {
    unsigned char f[256];
    static const unsigned char mask[4] = {0x12, 0x34, 0x56, 0x78};
    size_t i;
    if (n > 125) return;
    f[0] = (unsigned char)(0x80 | opcode);
    f[1] = (unsigned char)(0x80 | n);
    memcpy(f + 2, mask, 4);
    for (i = 0; i < n; i++) f[6 + i] = (unsigned char)(p[i] ^ mask[i & 3]);
    tsend(c->s, f, 6 + n);
}

static int all_zero(const ds_buf *b) {
    size_t i;
    for (i = 0; i < b->len; i++) {
        if (b->data[i]) return 0;
    }
    return 1;
}

static int wait_clients(ds_server *s, int want, int timeout_ms) {
    uint64_t end = ds_now_ms() + (uint64_t)timeout_ms;
    ds_server_info info;
    for (;;) {
        ds_server_get_info(s, &info);
        if (info.clients == want) return 1;
        if (ds_now_ms() >= end) return 0;
        ds_sleep_ms(5);
    }
}

/* --- tests -------------------------------------------------------------- */

static int counter;
static void bump(void *arg) {
    ds_mutex *m = arg;
    int i;
    for (i = 0; i < 1000; i++) {
        ds_mutex_lock(m);
        counter++;
        ds_mutex_unlock(m);
    }
}

static void test_os(void) {
    char name[256];
    uint64_t t0 = ds_now_ms(), t1;
    ds_mutex *m = ds_mutex_new();
    ds_thread *a = ds_thread_start(bump, m), *b = ds_thread_start(bump, m);
    CHECK(a != NULL && b != NULL);
    ds_thread_join(a);
    ds_thread_join(b);
    CHECK(counter == 2000);
    ds_mutex_free(m);
    ds_sleep_ms(20);
    t1 = ds_now_ms();
    CHECK(t1 >= t0 + 15 && t1 < t0 + 1000);
    ds_host_name(name, sizeof name);
    CHECK(name[0] != '\0');
}

static void test_netif(void) {
    ds_netif list[32];
    int n = ds_netif_list(list, 32), i, defaults = 0, ordered = 1;
    CHECK(n >= 1);
    for (i = 0; i < n; i++) {
        CHECK(list[i].ip[0] != '\0' && list[i].name[0] != '\0');
        CHECK(strncmp(list[i].ip, "169.254.", 8) != 0);
        if (list[i].is_default) {
            defaults++;
            if (i > 0 && !list[i - 1].is_default) ordered = 0;
        }
        if (i > 0 && list[i - 1].kind == DS_NETIF_VIRTUAL && !list[i].is_default && list[i].kind != DS_NETIF_VIRTUAL)
            ordered = 0;
    }
    CHECK(ordered);
    CHECK(n == 1 || strcmp(list[0].ip, "127.0.0.1") != 0);
    (void)defaults;
}

static void test_http(int port) {
    http_reply r;
    const unsigned char *p;

    CHECK(http_request(port, "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Type: text/html; charset=utf-8\r\n") != NULL);
    CHECK(strstr(r.head, "Content-Security-Policy: default-src 'none';") != NULL);
    CHECK(strstr(r.head, "Referrer-Policy: no-referrer\r\n") != NULL);
    CHECK(find_bytes(&r.body, "2.0.0") != NULL);
    CHECK(find_bytes(&r.body, "@VERSION@") == NULL);
    ds_buf_free(&r.body);

    CHECK(http_request(port, "HEAD / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Length: 0\r\n") == NULL);
    CHECK(r.body.len == 0);
    ds_buf_free(&r.body);

    CHECK(http_request(port, "GET /icon.png HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 200);
    CHECK(strstr(r.head, "Content-Type: image/png\r\n") != NULL);
    p = r.body.data;
    CHECK(r.body.len > 33 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0);
    if (r.body.len > 33) {
        CHECK(memcmp(p + 12, "IHDR", 4) == 0);
        CHECK(p[16] == 0 && p[17] == 0 && p[18] == 0 && p[19] == 192);
        CHECK(p[20] == 0 && p[21] == 0 && p[22] == 0 && p[23] == 192);
    }
    ds_buf_free(&r.body);

    CHECK(http_request(port, "GET /nope HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 404);
    ds_buf_free(&r.body);
    CHECK(http_request(port, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n", &r));
    CHECK(r.status == 405);
    ds_buf_free(&r.body);
    CHECK(http_request(port, "GET /ws HTTP/1.1\r\nHost: x\r\n\r\n", &r));
    CHECK(r.status == 426);
    ds_buf_free(&r.body);
    CHECK(http_request(port, "BROKEN\r\n\r\n", &r));
    CHECK(r.status == 400);
    ds_buf_free(&r.body);
}

static void test_stream(ds_server *srv, int port) {
    char head[1024];
    wsc c;
    wsmsg m;
    ds_server_info info;
    float *sine;
    unsigned char *expect;
    size_t i, sizes_ok = 1;
    int real = 0, first_ok = 0, silent = 0, zero_ok = 1, tone_chunks = 0;
    uint64_t t_first = 0, t_last = 0, end;
    unsigned char close_payload[2] = {0x03, 0xE8}; /* 1000 */

    ds_buf_init(&m.data);
    CHECK(ws_open(&c, port, head, sizeof head));
    CHECK(strncmp(head, "HTTP/1.1 101", 12) == 0);
    CHECK(strstr(head, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != NULL);

    CHECK(ws_read(&c, &m, 1000) && m.opcode == 1);
    ds_buf_put(&m.data, "", 1);
    CHECK(strstr((const char *)m.data.data, "\"type\":\"config\"") != NULL);
    CHECK(strstr((const char *)m.data.data, "\"sampleRate\":48000") != NULL);
    CHECK(strstr((const char *)m.data.data, "\"host\":\"Test\\\\host\"") != NULL);
    CHECK(wait_clients(srv, 1, 1000));

    ds_server_set_source(srv, 48000, "Test \"quoted\"");
    CHECK(ws_read_op(&c, &m, 1, 1000));
    ds_buf_put(&m.data, "", 1);
    CHECK(strstr((const char *)m.data.data, "\"source\":\"Test \\\"quoted\\\"\"") != NULL);
    ds_server_get_info(srv, &info);
    CHECK(info.sample_rate == 48000);

    /* 2920 frames in odd pieces: three whole chunks, 40 frames left over. */
    sine = malloc(2920 * 2 * sizeof *sine);
    expect = malloc(960 * 4);
    for (i = 0; i < 2920; i++) {
        float v = (float)(0.5 * sin(2.0 * 3.14159265358979 * 440.0 * (double)i / 48000.0));
        sine[i * 2] = v;
        sine[i * 2 + 1] = -v;
    }
    ds_pcm_to_wire(sine, 960, 2, expect);
    ds_server_push(srv, sine, 333, 2);
    ds_server_push(srv, sine + 333 * 2, 667, 2);
    ds_server_push(srv, sine + 1000 * 2, 960, 2);
    ds_server_push(srv, sine + 1960 * 2, 960, 2);
    end = ds_now_ms() + 1000;
    while (real < 3 && ds_now_ms() < end && ws_read_op(&c, &m, 2, 500)) {
        if (m.data.len != 3840) sizes_ok = 0;
        if (all_zero(&m.data)) continue;
        if (real == 0) first_ok = m.data.len == 960 * 4 && memcmp(m.data.data, expect, 960 * 4) == 0;
        real++;
    }
    CHECK(real == 3);
    CHECK(first_ok);
    CHECK(sizes_ok);
    ds_server_get_info(srv, &info);
    CHECK(info.has_signal);
    CHECK(info.level_db > -20.0 && info.level_db < 0.0);

    /* Nothing pushed: silent chunks in the 20 ms rhythm. */
    end = ds_now_ms() + 1000;
    while (silent < 16 && ds_now_ms() < end && ws_read_op(&c, &m, 2, 500)) {
        if (m.data.len != 3840 || !all_zero(&m.data)) zero_ok = 0;
        if (silent == 0) t_first = ds_now_ms();
        t_last = ds_now_ms();
        silent++;
    }
    CHECK(silent == 16);
    CHECK(zero_ok);
    /* 15 intervals of 20 ms; generous bounds for coarse timers. */
    CHECK(t_last - t_first >= 200 && t_last - t_first <= 600);

    ds_server_test_tone(srv);
    ds_server_get_info(srv, &info);
    CHECK(info.tone_playing);
    end = ds_now_ms() + 1000;
    while (tone_chunks < 5 && ds_now_ms() < end && ws_read_op(&c, &m, 2, 500)) {
        if (m.data.len == 3840 && !all_zero(&m.data)) tone_chunks++;
    }
    CHECK(tone_chunks == 5);
    ds_server_get_info(srv, &info);
    CHECK(info.tone_playing);
    CHECK(info.level_db > -20.0 && info.level_db < 0.0);

    /* A ping is answered with a pong carrying the same bytes. */
    ws_send(&c, 0x9, (const unsigned char *)"hi", 2);
    CHECK(ws_read_op(&c, &m, 0xA, 1000) && m.data.len == 2 && memcmp(m.data.data, "hi", 2) == 0);

    /* Our close is answered with a close, then the client is gone. */
    ws_send(&c, 0x8, close_payload, 2);
    CHECK(ws_read_op(&c, &m, 0x8, 1000) && m.data.len == 2 && m.data.data[0] == 0x03 && m.data.data[1] == 0xE8);
    ds_server_get_info(srv, &info);
    CHECK(wait_clients(srv, 0, 1000));
    ws_close_socket(&c);
    ds_buf_free(&m.data);
    free(sine);
    free(expect);
}

static void test_stop(ds_server *srv, int port) {
    char head[1024];
    wsc c;
    wsmsg m;
    int got = 0;
    ds_buf_init(&m.data);
    CHECK(ws_open(&c, port, head, sizeof head));
    CHECK(wait_clients(srv, 1, 1000));
    ds_server_stop(srv);
    if (ws_read_op(&c, &m, 0x8, 1000) && m.data.len >= 2) got = m.data.data[0] * 256 + m.data.data[1];
    CHECK(got == 1001);
    ws_close_socket(&c);
    ds_buf_free(&m.data);
}

void test_engine(void) {
    char err[256] = "";
    ds_server *srv = NULL, *again;
    int port = 0, p;
    uint64_t t0 = ds_now_ms();

#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
#endif
    test_os();
    test_netif();

    for (p = 28765; p < 28865 && !srv; p++) {
        srv = ds_server_start(p, "Test\\host", err, sizeof err);
        if (srv) port = p;
    }
    CHECK(srv != NULL);
    if (!srv) return;

    again = ds_server_start(port, "x", err, sizeof err);
    CHECK(again == NULL);
    CHECK(strstr(err, "is in use by another program.") != NULL);
    if (again) ds_server_stop(again);

    test_http(port);
    test_stream(srv, port);
    test_stop(srv, port);
    CHECK(ds_now_ms() - t0 < 5000);
}
