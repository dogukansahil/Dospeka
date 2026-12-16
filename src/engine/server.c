/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The streaming server: one network thread with select() serves the page,
 * the icon and the WebSocket stream. The capture thread only cuts its
 * sound into chunks and queues them under a short lock; every socket
 * operation happens on the network thread, so capture never waits for the
 * network. The network thread also makes the keep-alive silence and the
 * test tone, paced by a deadline clock.
 */
#ifdef _WIN32
/* Room for the listening socket, the wake-up socket and every client. */
#define FD_SETSIZE 128
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/client_page.h"
#include "core/dsbuf.h"
#include "core/http.h"
#include "core/icon.h"
#include "core/pcm.h"
#include "core/png.h"
#include "core/ws.h"
#include "engine/os.h"
#include "engine/server.h"
#include "version.h"

#define MAX_CONNS 64          /* WebSocket clients plus page and icon requests */
#define HANDSHAKE_MS 10000    /* a request (or the upgrade) must arrive by then */
#define PING_MS 15000
#define IDLE_MS 45000         /* nothing received from a WebSocket client */
#define CLOSE_LINGER_MS 2000  /* waiting for the peer after our close */
#define STOP_LINGER_MS 500    /* the same, while stopping */
#define QUIET_MS 100          /* no sound pushed this long: send silence */
#define QUEUE_MAX_AUDIO 50    /* one second of chunks waiting for the thread */
#define SILENT_RMS (1.0 / 65536.0) /* below half a 16-bit step */
#define DEFAULT_RATE 48000

static const char page_headers[] =
    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
    "img-src 'self'; connect-src 'self' ws: wss:; media-src 'self' blob: mediastream:; base-uri 'none'; "
    "form-action 'none'; frame-ancestors 'none'\r\n"
    "Referrer-Policy: no-referrer\r\n";
static const char icon_headers[] = "Referrer-Policy: no-referrer\r\n";

enum { Q_AUDIO, Q_CONFIG };

/* A message from the producers (capture, set_source) to the thread. */
typedef struct qitem {
    struct qitem *next;
    int kind;
    size_t len;
    unsigned char data[1];
} qitem;

enum { C_HTTP, C_WS, C_CLOSING };

typedef struct conn {
    sock_t fd;
    int state;
    int shut;          /* our sending side is shut down */
    ds_buf in, out;
    uint64_t t_start;  /* accepted, or last response on a kept-alive connection */
    uint64_t t_rx;     /* last byte received */
    uint64_t t_ping;   /* last ping sent */
    uint64_t t_close;  /* entered C_CLOSING */
} conn;

struct ds_server {
    ds_thread *thread;
    sock_t listen_fd;
#ifdef _WIN32
    sock_t wake_r, wake_w;
#else
    int wake_r, wake_w;
#endif
    char host[256];
    ds_buf page; /* the page with the version filled in */
    ds_buf icon; /* PNG */

    /* Shared with the producers, under mu. */
    ds_mutex *mu;
    qitem *q_head, *q_tail;
    int q_audio;
    int wake_pending;
    int quit;
    int tone_request;
    int rate;            /* 0 before the first source */
    char source[256];
    int clients;
    double level_db;
    uint64_t level_ms;   /* when level_db was set */
    int tone_playing;
    int have_signal;
    uint64_t signal_ms;

    /* Capture side, under push_mu (taken before mu, never after). */
    ds_mutex *push_mu;
    float *acc;
    size_t acc_frames, acc_cap_frames;
    int acc_channels;
    int acc_rate;

    /* Network thread only. */
    conn *conns[MAX_CONNS];
    int nconns;
    ds_buf config;       /* the config message text clients get now */
    int net_rate;        /* rate of that config */
    uint64_t last_audio_ms; /* last pushed chunk taken from the queue */
    int gen_active;      /* the thread is producing silence or tone */
    uint64_t gen_deadline;
    ds_tone tone;
    int tone_on;
    ds_buf frame;        /* scratch for one outgoing WebSocket frame */
};

static int wsa_started;

/* --- sockets ---------------------------------------------------------- */

static int sock_error(void) {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static int would_block(int e) {
#ifdef _WIN32
    return e == WSAEWOULDBLOCK || e == WSAEINTR || e == WSAEINPROGRESS;
#else
    return e == EAGAIN || e == EWOULDBLOCK || e == EINTR;
#endif
}

static void sock_close(sock_t fd) {
    if (fd == BAD_SOCK) return;
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

static void sock_shutdown_send(sock_t fd) {
#ifdef _WIN32
    shutdown(fd, SD_SEND);
#else
    shutdown(fd, SHUT_WR);
#endif
}

/* Non-blocking, and not inherited by programs the front end starts (which
 * would otherwise keep the port open). */
static void sock_prepare(sock_t fd) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(fd, FIONBIO, &on);
    SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0);
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
    {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
#endif
#endif
}

static long sock_send(sock_t fd, const unsigned char *p, size_t n) {
    int chunk = n > 65536 ? 65536 : (int)n;
    return (long)send(fd, (const char *)p, chunk, SEND_FLAGS);
}

static long sock_recv(sock_t fd, unsigned char *p, size_t n) {
    return (long)recv(fd, (char *)p, (int)n, 0);
}

/* A wake-up channel the select() loop listens to: a pipe on POSIX, and on
 * Windows (where select() takes sockets only) two connected UDP sockets
 * on the loopback address. */
static int wake_open(ds_server *s) {
#ifdef _WIN32
    struct sockaddr_in a, b;
    int len = (int)sizeof a;
    s->wake_r = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    s->wake_w = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s->wake_r == BAD_SOCK || s->wake_w == BAD_SOCK) return 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    b = a;
    if (bind(s->wake_r, (struct sockaddr *)&a, sizeof a) != 0) return 0;
    if (getsockname(s->wake_r, (struct sockaddr *)&a, &len) != 0) return 0;
    if (bind(s->wake_w, (struct sockaddr *)&b, sizeof b) != 0) return 0;
    len = (int)sizeof b;
    if (getsockname(s->wake_w, (struct sockaddr *)&b, &len) != 0) return 0;
    if (connect(s->wake_w, (struct sockaddr *)&a, sizeof a) != 0) return 0;
    if (connect(s->wake_r, (struct sockaddr *)&b, sizeof b) != 0) return 0;
    sock_prepare(s->wake_r);
    sock_prepare(s->wake_w);
    return 1;
#else
    int p[2];
    if (pipe(p) != 0) return 0;
    s->wake_r = p[0];
    s->wake_w = p[1];
    sock_prepare(p[0]);
    sock_prepare(p[1]);
    return 1;
#endif
}

static void wake_close(ds_server *s) {
#ifdef _WIN32
    sock_close(s->wake_r);
    sock_close(s->wake_w);
#else
    if (s->wake_r >= 0) close(s->wake_r);
    if (s->wake_w >= 0) close(s->wake_w);
#endif
}

/* Called with mu held. One byte per batch is enough to end select(). */
static void wake_locked(ds_server *s) {
    char c = 1;
    if (s->wake_pending) return;
    s->wake_pending = 1;
#ifdef _WIN32
    send(s->wake_w, &c, 1, 0);
#else
    if (write(s->wake_w, &c, 1) < 0) {
        /* A full pipe already holds a wake-up. */
    }
#endif
}

static void wake_drain(ds_server *s) {
    char tmp[64];
#ifdef _WIN32
    while (recv(s->wake_r, tmp, (int)sizeof tmp, 0) > 0) {
    }
#else
    while (read(s->wake_r, tmp, sizeof tmp) > 0) {
    }
#endif
}

/* --- messages --------------------------------------------------------- */

static void json_string(ds_buf *b, const char *str) {
    const unsigned char *p = (const unsigned char *)str;
    ds_buf_puts(b, "\"");
    for (; *p; p++) {
        switch (*p) {
        case '"': ds_buf_puts(b, "\\\""); break;
        case '\\': ds_buf_puts(b, "\\\\"); break;
        case '\n': ds_buf_puts(b, "\\n"); break;
        case '\r': ds_buf_puts(b, "\\r"); break;
        case '\t': ds_buf_puts(b, "\\t"); break;
        case '\b': ds_buf_puts(b, "\\b"); break;
        case '\f': ds_buf_puts(b, "\\f"); break;
        default:
            if (*p < 0x20) ds_buf_printf(b, "\\u%04x", (unsigned)*p);
            else ds_buf_put(b, p, 1); /* UTF-8 passes through */
        }
    }
    ds_buf_puts(b, "\"");
}

/* The client cannot build an audio graph at 0 Hz, so before the first
 * source the stream is declared (and the silence made) at 48 kHz. */
static int wire_rate(int rate) {
    return rate > 0 ? rate : DEFAULT_RATE;
}

static void build_config(ds_buf *b, int rate, const char *host, const char *source) {
    ds_buf_clear(b);
    ds_buf_printf(b,
                  "{\"type\":\"config\",\"sampleRate\":%d,\"channels\":%d,\"format\":\"s16le\",\"chunkMs\":%d,"
                  "\"version\":\"%s\",\"host\":",
                  wire_rate(rate), DS_WIRE_CHANNELS, DS_CHUNK_MS, DOSPEKA_VERSION_STR);
    json_string(b, host);
    ds_buf_puts(b, ",\"source\":");
    json_string(b, source);
    ds_buf_puts(b, "}");
}

/* Called with mu held. */
static void enqueue_locked(ds_server *s, qitem *it) {
    it->next = NULL;
    if (s->q_tail) s->q_tail->next = it;
    else s->q_head = it;
    s->q_tail = it;
    if (it->kind == Q_AUDIO) s->q_audio++;
    wake_locked(s);
}

static qitem *new_item(int kind, const void *data, size_t len) {
    qitem *it = ds_xmalloc(sizeof *it + len);
    it->kind = kind;
    it->len = len;
    if (len) memcpy(it->data, data, len);
    return it;
}

static void free_queue(qitem *it) {
    while (it) {
        qitem *next = it->next;
        free(it);
        it = next;
    }
}

/* --- connections ------------------------------------------------------ */

static conn *conn_new(sock_t fd, uint64_t now) {
    conn *c = ds_xcalloc(1, sizeof *c);
    c->fd = fd;
    c->state = C_HTTP;
    ds_buf_init(&c->in);
    ds_buf_init(&c->out);
    c->t_start = c->t_rx = c->t_ping = now;
    return c;
}

static void conn_free(conn *c) {
    sock_close(c->fd);
    ds_buf_free(&c->in);
    ds_buf_free(&c->out);
    free(c);
}

static void begin_close(conn *c, uint64_t now) {
    if (c->state == C_CLOSING) return;
    c->state = C_CLOSING;
    c->t_close = now;
    ds_buf_clear(&c->in);
}

/* Sends what fits without blocking; returns 0 when the connection broke. */
static int conn_flush(conn *c) {
    while (c->out.len > 0) {
        long n = sock_send(c->fd, c->out.data, c->out.len);
        if (n > 0) {
            ds_buf_consume(&c->out, (size_t)n);
        } else {
            return n < 0 && would_block(sock_error());
        }
    }
    return 1;
}

static size_t backlog_bytes(int rate) {
    return (size_t)wire_rate(rate) * DS_WIRE_CHANNELS * 2 * DS_SERVER_MAX_BACKLOG_MS / 1000;
}

/* Puts one audio chunk to every listening client. A client already holding
 * more than the backlog misses this chunk whole, so frames are never cut. */
static void broadcast_audio(ds_server *s, const unsigned char *pcm, size_t len) {
    size_t limit = backlog_bytes(s->net_rate);
    int i, built = 0;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state != C_WS || c->out.len > limit) continue;
        if (!built) {
            ds_buf_clear(&s->frame);
            ds_ws_frame(&s->frame, DS_WS_BINARY, pcm, len);
            built = 1;
        }
        ds_buf_put(&c->out, s->frame.data, s->frame.len);
    }
}

static void broadcast_config(ds_server *s) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state == C_WS) ds_ws_frame(&c->out, DS_WS_TEXT, s->config.data, s->config.len);
    }
}

static int count_ws(const ds_server *s) {
    int i, n = 0;
    for (i = 0; i < s->nconns; i++) n += s->conns[i]->state == C_WS;
    return n;
}

/* --- HTTP ------------------------------------------------------------- */

static void respond_error(conn *c, int status, const char *extra, uint64_t now) {
    char headers[256];
    const char *reason = ds_http_reason(status);
    char body[128];
    snprintf(body, sizeof body, "%d %s\n", status, reason);
    snprintf(headers, sizeof headers, "%sConnection: close\r\n", extra ? extra : "");
    ds_http_response(&c->out, status, "text/plain; charset=utf-8", body, strlen(body), headers);
    begin_close(c, now);
}

static void respond_file(conn *c, const ds_http_request *req, const char *type, const ds_buf *body,
                         const char *extra, uint64_t now) {
    char headers[1024];
    size_t before;
    snprintf(headers, sizeof headers, "%s%s", extra, req->keep_alive ? "" : "Connection: close\r\n");
    before = c->out.len;
    ds_http_response(&c->out, 200, type, body->data, body->len, headers);
    if (strcmp(req->method, "HEAD") == 0) c->out.len = before + (c->out.len - before - body->len);
    if (req->keep_alive) c->t_start = now;
    else begin_close(c, now);
}

static void handle_ws_bytes(ds_server *s, conn *c, uint64_t now);

static void handle_http(ds_server *s, conn *c, uint64_t now) {
    while (c->state == C_HTTP && c->in.len > 0) {
        ds_http_request req;
        int head = ds_http_parse((const char *)c->in.data, c->in.len, &req);
        if (head == 0) return;
        if (head == -2) {
            respond_error(c, 431, NULL, now);
            return;
        }
        if (head < 0) {
            respond_error(c, 400, NULL, now);
            return;
        }
        ds_buf_consume(&c->in, (size_t)head);
        if (strcmp(req.method, "GET") != 0 && strcmp(req.method, "HEAD") != 0) {
            respond_error(c, 405, "Allow: GET, HEAD\r\n", now);
        } else if (strcmp(req.path, "/") == 0) {
            respond_file(c, &req, "text/html; charset=utf-8", &s->page, page_headers, now);
        } else if (strcmp(req.path, "/icon.png") == 0) {
            respond_file(c, &req, "image/png", &s->icon, icon_headers, now);
        } else if (strcmp(req.path, "/ws") == 0) {
            if (strcmp(req.method, "GET") != 0 || !req.upgrade_websocket || !req.ws_key[0] || req.ws_version != 13) {
                respond_error(c, 426, "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\n", now);
            } else if (count_ws(s) >= DS_SERVER_MAX_CLIENTS) {
                respond_error(c, 503, NULL, now);
            } else {
                ds_ws_handshake_response(&c->out, req.ws_key);
                ds_ws_frame(&c->out, DS_WS_TEXT, s->config.data, s->config.len);
                c->state = C_WS;
                c->t_rx = c->t_ping = now;
                handle_ws_bytes(s, c, now); /* frames sent right behind the request */
            }
        } else {
            respond_error(c, 404, NULL, now);
        }
    }
}

/* --- WebSocket -------------------------------------------------------- */

/* The payload length a frame header declares, or 0 while incomplete;
 * tells "too big" (1009) apart from other protocol errors (1002). */
static unsigned long long declared_length(const unsigned char *b, size_t len) {
    unsigned long long n;
    int i;
    if (len < 2) return 0;
    n = b[1] & 0x7F;
    if (n == 126) {
        if (len < 4) return 0;
        return ((unsigned long long)b[2] << 8) | b[3];
    }
    if (n == 127) {
        if (len < 10) return 0;
        n = 0;
        for (i = 0; i < 8; i++) n = (n << 8) | b[2 + i];
    }
    return n;
}

static void handle_ws_bytes(ds_server *s, conn *c, uint64_t now) {
    (void)s;
    while (c->state == C_WS && c->in.len > 0) {
        ds_ws_frame_info f;
        long n = ds_ws_parse(c->in.data, c->in.len, &f);
        if (n == 0) return;
        if (n < 0) {
            int code = declared_length(c->in.data, c->in.len) > DS_WS_MAX_CLIENT_PAYLOAD ? 1009 : 1002;
            ds_ws_close_frame(&c->out, code, NULL);
            begin_close(c, now);
            return;
        }
        if (f.opcode == DS_WS_PING) {
            ds_ws_frame(&c->out, DS_WS_PONG, f.payload, f.payload_len);
        } else if (f.opcode == DS_WS_CLOSE) {
            /* Echo the status code, as RFC 6455 section 5.5.1 suggests. */
            ds_ws_frame(&c->out, DS_WS_CLOSE, f.payload, f.payload_len >= 2 ? 2 : 0);
            begin_close(c, now);
            return;
        }
        /* Pongs, text and binary from clients carry nothing we use. */
        ds_buf_consume(&c->in, (size_t)n);
    }
}

/* --- reading ---------------------------------------------------------- */

static void conn_read(ds_server *s, conn *c, uint64_t now, int *dead) {
    unsigned char tmp[4096];
    int rounds;
    for (rounds = 0; rounds < 16; rounds++) {
        long n = sock_recv(c->fd, tmp, sizeof tmp);
        if (n == 0) {
            *dead = 1;
            return;
        }
        if (n < 0) {
            if (!would_block(sock_error())) *dead = 1;
            return;
        }
        c->t_rx = now;
        if (c->state == C_CLOSING) continue; /* discarded while closing */
        ds_buf_put(&c->in, tmp, (size_t)n);
        if (c->state == C_HTTP) handle_http(s, c, now);
        else if (c->state == C_WS) handle_ws_bytes(s, c, now);
        if ((size_t)n < sizeof tmp) return;
    }
}

static void accept_new(ds_server *s, uint64_t now) {
    for (;;) {
        struct sockaddr_in addr;
#ifdef _WIN32
        int alen = (int)sizeof addr;
#else
        socklen_t alen = sizeof addr;
#endif
        int one = 1;
        sock_t fd = accept(s->listen_fd, (struct sockaddr *)&addr, &alen);
        if (fd == BAD_SOCK) return;
#ifndef _WIN32
        if (fd >= FD_SETSIZE) { /* select() cannot watch it */
            close(fd);
            continue;
        }
#endif
        if (s->nconns >= MAX_CONNS) {
            sock_close(fd);
            continue;
        }
        sock_prepare(fd);
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
        s->conns[s->nconns++] = conn_new(fd, now);
    }
}

/* --- the sound the thread makes itself -------------------------------- */

static void set_level(ds_server *s, double db, uint64_t now) {
    ds_mutex_lock(s->mu);
    s->level_db = db;
    s->level_ms = now;
    ds_mutex_unlock(s->mu);
}

/* Makes the silence and tone chunks that are due. A deadline that moves
 * by exactly one chunk each time keeps the rate right however late the
 * thread wakes; after a long stall it restarts instead of bursting. */
static void generate(ds_server *s, uint64_t now, int ws_clients) {
    int rate = wire_rate(s->net_rate);
    size_t frames = ds_chunk_frames(rate);
    int quiet = now - s->last_audio_ms >= QUIET_MS;
    int want_silence = ws_clients > 0 && quiet;
    float *buf = NULL;
    unsigned char *pcm = NULL;

    if (!s->tone_on && !want_silence) {
        s->gen_active = 0;
        return;
    }
    if (!s->gen_active || now > s->gen_deadline + 10 * DS_CHUNK_MS) {
        s->gen_active = 1;
        s->gen_deadline = now;
    }
    while (now >= s->gen_deadline && (s->tone_on || want_silence)) {
        if (!pcm) {
            buf = ds_xcalloc(frames * 2, sizeof *buf);
            pcm = ds_xcalloc(frames, 4);
        }
        if (s->tone_on) {
            size_t got = ds_tone_fill(&s->tone, buf, frames);
            if (got < frames) memset(buf + got * 2, 0, (frames - got) * 2 * sizeof *buf);
            ds_pcm_to_wire(buf, frames, 2, pcm);
            set_level(s, ds_dbfs(ds_pcm_rms(buf, frames * 2)), now);
            if (got < frames) {
                s->tone_on = 0;
                ds_mutex_lock(s->mu);
                s->tone_playing = 0;
                ds_mutex_unlock(s->mu);
            }
            if (got > 0) broadcast_audio(s, pcm, frames * 4);
        } else {
            memset(pcm, 0, frames * 4);
            broadcast_audio(s, pcm, frames * 4);
        }
        s->gen_deadline += DS_CHUNK_MS;
    }
    free(buf);
    free(pcm);
}

/* Takes what the producers queued and hands it to the clients. */
static void take_queue(ds_server *s, uint64_t now) {
    qitem *it, *list;
    int tone_request;
    ds_mutex_lock(s->mu);
    list = s->q_head;
    s->q_head = s->q_tail = NULL;
    s->q_audio = 0;
    s->wake_pending = 0;
    tone_request = s->tone_request;
    s->tone_request = 0;
    ds_mutex_unlock(s->mu);

    for (it = list; it; it = it->next) {
        if (it->kind == Q_CONFIG) {
            /* data: rate as text, a NUL, then the JSON. */
            size_t rl = strlen((const char *)it->data);
            int rate = atoi((const char *)it->data);
            ds_buf_clear(&s->config);
            ds_buf_put(&s->config, it->data + rl + 1, it->len - rl - 1);
            if (s->tone_on && wire_rate(rate) != wire_rate(s->net_rate)) {
                s->tone_on = 0; /* its chunks would no longer match the stream */
                ds_mutex_lock(s->mu);
                s->tone_playing = 0;
                ds_mutex_unlock(s->mu);
            }
            s->net_rate = rate;
            broadcast_config(s);
        } else if (!s->tone_on) {
            s->last_audio_ms = now;
            s->gen_active = 0;
            broadcast_audio(s, it->data, it->len);
        }
    }
    free_queue(list);

    if (tone_request) {
        ds_tone_init(&s->tone, wire_rate(s->net_rate), 440.0, 1.2, 0.25);
        s->tone_on = 1;
    }
}

/* --- the network thread ----------------------------------------------- */

static void timers(ds_server *s, uint64_t now) {
    int i;
    for (i = 0; i < s->nconns; i++) {
        conn *c = s->conns[i];
        if (c->state == C_HTTP && now - c->t_start >= HANDSHAKE_MS) {
            begin_close(c, now);
        } else if (c->state == C_WS) {
            if (now - c->t_rx >= IDLE_MS) {
                ds_ws_close_frame(&c->out, 1001, "Timeout");
                begin_close(c, now);
            } else if (now - c->t_ping >= PING_MS) {
                ds_ws_frame(&c->out, DS_WS_PING, NULL, 0);
                c->t_ping = now;
            }
        }
    }
}

/* Removes closed connections; a closing one goes once its output is sent
 * and the peer has finished, or after the linger time. */
static void reap(ds_server *s, uint64_t now, int linger) {
    int i = 0;
    while (i < s->nconns) {
        conn *c = s->conns[i];
        int drop = c->fd == BAD_SOCK;
        if (!drop && c->state == C_CLOSING) {
            if (c->out.len == 0 && !c->shut) {
                sock_shutdown_send(c->fd);
                c->shut = 1;
            }
            if (now - c->t_close >= (uint64_t)linger) drop = 1;
        }
        if (drop) {
            conn_free(c);
            s->conns[i] = s->conns[--s->nconns];
        } else {
            i++;
        }
    }
}

static void publish_clients(ds_server *s) {
    int n = count_ws(s);
    ds_mutex_lock(s->mu);
    s->clients = n;
    ds_mutex_unlock(s->mu);
}

static void net_thread(void *arg) {
    ds_server *s = arg;
    int stopping = 0;
    uint64_t stop_at = 0;

    for (;;) {
        fd_set rd, wr;
        struct timeval tv;
        int i, quit, maxfd = 0, ws_clients;
        long wait_ms = 250;
        uint64_t now = ds_now_ms();

        ds_mutex_lock(s->mu);
        quit = s->quit;
        ds_mutex_unlock(s->mu);
        if (quit && !stopping) {
            stopping = 1;
            stop_at = now;
            sock_close(s->listen_fd);
            s->listen_fd = BAD_SOCK;
            for (i = 0; i < s->nconns; i++) {
                conn *c = s->conns[i];
                if (c->state == C_WS) ds_ws_close_frame(&c->out, 1001, "Going away");
                begin_close(c, now);
            }
        }
        if (stopping) {
            for (i = 0; i < s->nconns; i++) {
                if (!conn_flush(s->conns[i])) {
                    sock_close(s->conns[i]->fd);
                    s->conns[i]->fd = BAD_SOCK;
                }
            }
            reap(s, now, STOP_LINGER_MS);
            if (s->nconns == 0 || now - stop_at >= STOP_LINGER_MS) break;
            wait_ms = 20;
        } else {
            take_queue(s, now);
            timers(s, now);
            ws_clients = count_ws(s);
            generate(s, now, ws_clients);
            for (i = 0; i < s->nconns; i++) {
                if (!conn_flush(s->conns[i])) {
                    sock_close(s->conns[i]->fd);
                    s->conns[i]->fd = BAD_SOCK;
                }
            }
            reap(s, now, CLOSE_LINGER_MS);
            publish_clients(s);
            if (s->gen_active || s->tone_on) {
                wait_ms = s->gen_deadline > now ? (long)(s->gen_deadline - now) : 0;
            }
        }

        FD_ZERO(&rd);
        FD_ZERO(&wr);
#ifdef _WIN32
        FD_SET(s->wake_r, &rd);
        if (s->listen_fd != BAD_SOCK) FD_SET(s->listen_fd, &rd);
#else
        FD_SET(s->wake_r, &rd);
        maxfd = s->wake_r;
        if (s->listen_fd != BAD_SOCK) {
            FD_SET(s->listen_fd, &rd);
            if (s->listen_fd > maxfd) maxfd = s->listen_fd;
        }
#endif
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            FD_SET(c->fd, &rd);
            if (c->out.len > 0) FD_SET(c->fd, &wr);
#ifndef _WIN32
            if (c->fd > maxfd) maxfd = c->fd;
#endif
        }
        tv.tv_sec = wait_ms / 1000;
        tv.tv_usec = (wait_ms % 1000) * 1000;
        if (select(maxfd + 1, &rd, &wr, NULL, &tv) <= 0) continue;

        now = ds_now_ms();
        if (FD_ISSET(s->wake_r, &rd)) wake_drain(s);
        if (s->listen_fd != BAD_SOCK && FD_ISSET(s->listen_fd, &rd)) accept_new(s, now);
        for (i = 0; i < s->nconns; i++) {
            conn *c = s->conns[i];
            int dead = 0;
            if (FD_ISSET(c->fd, &rd)) conn_read(s, c, now, &dead);
            if (dead) {
                sock_close(c->fd);
                c->fd = BAD_SOCK;
            }
        }
        /* Writable sockets are flushed at the top of the loop. */
    }

    while (s->nconns > 0) conn_free(s->conns[--s->nconns]);
}

/* --- public interface ------------------------------------------------- */

static ds_buf page_with_version(void) {
    static const char mark[] = "@VERSION@";
    size_t ml = sizeof mark - 1, i = 0;
    ds_buf b;
    ds_buf_init(&b);
    while (i < ds_client_page_len) {
        if (i + ml <= ds_client_page_len && memcmp(ds_client_page + i, mark, ml) == 0) {
            ds_buf_puts(&b, DOSPEKA_VERSION_STR);
            i += ml;
        } else {
            ds_buf_put(&b, ds_client_page + i, 1);
            i++;
        }
    }
    return b;
}

static void bind_error(int port, int e, char *err, size_t errlen) {
#ifdef _WIN32
    int in_use = e == WSAEADDRINUSE;
    int denied = e == WSAEACCES;
#else
    int in_use = e == EADDRINUSE;
    int denied = e == EACCES;
#endif
    if (!err || !errlen) return;
    if (in_use) snprintf(err, errlen, "Port %d is in use by another program.", port);
    else if (denied) snprintf(err, errlen, "Port %d cannot be used: access denied.", port);
    else snprintf(err, errlen, "Could not open port %d (error %d).", port, e);
}

static void free_server(ds_server *s) {
    sock_close(s->listen_fd);
    wake_close(s);
    free_queue(s->q_head);
    ds_buf_free(&s->page);
    ds_buf_free(&s->icon);
    ds_buf_free(&s->config);
    ds_buf_free(&s->frame);
    ds_mutex_free(s->mu);
    ds_mutex_free(s->push_mu);
    free(s->acc);
    free(s);
}

ds_server *ds_server_start(int port, const char *host_name, char *err, size_t errlen) {
    ds_server *s;
    struct sockaddr_in addr;
    unsigned char *rgba;
    int one = 1, e;

    if (err && errlen) err[0] = '\0';
#ifdef _WIN32
    if (!wsa_started) {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
            if (err && errlen) snprintf(err, errlen, "Networking is not available.");
            return NULL;
        }
        wsa_started = 1;
    }
#else
    (void)wsa_started;
#endif
    if (port <= 0 || port > 65535) {
        if (err && errlen) snprintf(err, errlen, "Port %d is not valid.", port);
        return NULL;
    }

    s = ds_xcalloc(1, sizeof *s);
    s->listen_fd = BAD_SOCK;
    s->wake_r = s->wake_w = BAD_SOCK;
    s->mu = ds_mutex_new();
    s->push_mu = ds_mutex_new();
    s->level_db = ds_dbfs(0.0);
    ds_buf_init(&s->config);
    ds_buf_init(&s->frame);
    snprintf(s->host, sizeof s->host, "%s", host_name ? host_name : "PC");
    build_config(&s->config, 0, s->host, "");

    s->listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s->listen_fd == BAD_SOCK) {
        bind_error(port, sock_error(), err, errlen);
        free_server(s);
        return NULL;
    }
#ifdef _WIN32
    /* Nobody else may bind the port while we hold it, not even with
     * SO_REUSEADDR (which on Windows would let them take it over). */
    setsockopt(s->listen_fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one);
#else
    /* Restarting right away must not fail on connections in TIME_WAIT. */
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(s->listen_fd, 16) != 0) {
        e = sock_error();
        bind_error(port, e, err, errlen);
        free_server(s);
        return NULL;
    }
    sock_prepare(s->listen_fd);
    if (!wake_open(s)) {
        bind_error(port, sock_error(), err, errlen);
        free_server(s);
        return NULL;
    }

    s->page = page_with_version();
    ds_buf_init(&s->icon);
    rgba = ds_xmalloc((size_t)192 * 192 * 4);
    ds_icon_render(192, 0, rgba);
    ds_png_rgba(&s->icon, rgba, 192, 192);
    free(rgba);

    s->thread = ds_thread_start(net_thread, s);
    if (!s->thread) {
        if (err && errlen) snprintf(err, errlen, "Could not start the network thread.");
        free_server(s);
        return NULL;
    }
    return s;
}

void ds_server_stop(ds_server *s) {
    if (!s) return;
    ds_mutex_lock(s->mu);
    s->quit = 1;
    wake_locked(s);
    ds_mutex_unlock(s->mu);
    ds_thread_join(s->thread);
    free_server(s);
}

void ds_server_set_source(ds_server *s, int sample_rate, const char *source_name) {
    const char *name = source_name ? source_name : "";
    if (!s) return;
    if (sample_rate < 0) sample_rate = 0;
    ds_mutex_lock(s->push_mu);
    ds_mutex_lock(s->mu);
    if (sample_rate != s->rate || strncmp(name, s->source, sizeof s->source - 1) != 0) {
        ds_buf msg;
        char rate_text[16];
        s->rate = sample_rate;
        snprintf(s->source, sizeof s->source, "%s", name);
        ds_buf_init(&msg);
        snprintf(rate_text, sizeof rate_text, "%d", sample_rate);
        ds_buf_put(&msg, rate_text, strlen(rate_text) + 1);
        {
            ds_buf json;
            ds_buf_init(&json);
            build_config(&json, sample_rate, s->host, s->source);
            ds_buf_put(&msg, json.data, json.len);
            ds_buf_free(&json);
        }
        enqueue_locked(s, new_item(Q_CONFIG, msg.data, msg.len));
        ds_buf_free(&msg);
    }
    ds_mutex_unlock(s->mu);
    if (wire_rate(sample_rate) != s->acc_rate) s->acc_frames = 0; /* old rate's frames would not fit */
    s->acc_rate = wire_rate(sample_rate);
    ds_mutex_unlock(s->push_mu);
}

/* Called with push_mu held: one full chunk in acc becomes a queue item. */
static void emit_chunk(ds_server *s, size_t frames) {
    qitem *it = ds_xmalloc(sizeof *it + frames * 4);
    float rms;
    uint64_t now = ds_now_ms();
    it->kind = Q_AUDIO;
    it->len = ds_pcm_to_wire(s->acc, frames, s->acc_channels, it->data);
    rms = ds_pcm_rms(s->acc, frames * (size_t)s->acc_channels);
    ds_mutex_lock(s->mu);
    if (s->tone_playing || s->q_audio >= QUEUE_MAX_AUDIO) {
        free(it); /* the thread is stalled or the tone has the stream */
    } else {
        enqueue_locked(s, it);
        s->level_db = ds_dbfs(rms);
        s->level_ms = now;
        if (rms >= SILENT_RMS) {
            s->have_signal = 1;
            s->signal_ms = now;
        }
    }
    ds_mutex_unlock(s->mu);
}

void ds_server_push(ds_server *s, const float *frames, size_t count, int channels) {
    size_t chunk;
    if (!s || !frames || channels <= 0) return;
    ds_mutex_lock(s->push_mu);
    if (!s->acc_rate) s->acc_rate = DEFAULT_RATE;
    chunk = ds_chunk_frames(s->acc_rate);
    if (channels != s->acc_channels || s->acc_cap_frames < chunk) {
        free(s->acc);
        s->acc = ds_xmalloc(chunk * (size_t)channels * sizeof *s->acc);
        s->acc_cap_frames = chunk;
        s->acc_channels = channels;
        s->acc_frames = 0;
    }
    while (count > 0) {
        size_t take = chunk - s->acc_frames;
        if (take > count) take = count;
        memcpy(s->acc + s->acc_frames * (size_t)channels, frames, take * (size_t)channels * sizeof *frames);
        s->acc_frames += take;
        frames += take * (size_t)channels;
        count -= take;
        if (s->acc_frames == chunk) {
            emit_chunk(s, chunk);
            s->acc_frames = 0;
        }
    }
    ds_mutex_unlock(s->push_mu);
}

void ds_server_test_tone(ds_server *s) {
    if (!s) return;
    ds_mutex_lock(s->mu);
    s->tone_request = 1;
    s->tone_playing = 1;
    wake_locked(s);
    ds_mutex_unlock(s->mu);
}

void ds_server_get_info(ds_server *s, ds_server_info *out) {
    uint64_t now = ds_now_ms();
    memset(out, 0, sizeof *out);
    if (!s) return;
    ds_mutex_lock(s->mu);
    out->clients = s->clients;
    out->sample_rate = s->rate;
    out->tone_playing = s->tone_playing;
    /* No sound for a while: the meter falls to silence instead of
     * freezing at the last chunk. */
    out->level_db = (now - s->level_ms <= 250 || s->tone_playing) ? s->level_db : ds_dbfs(0.0);
    out->has_signal = s->have_signal && now - s->signal_ms < 1000;
    ds_mutex_unlock(s->mu);
}
