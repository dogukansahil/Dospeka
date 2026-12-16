/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * HTTP/1.1 request head parser and response writer.
 */
#include "http.h"

#include <stdio.h>
#include <string.h>

static int lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/* Case-insensitive compare of n bytes of a with the lower case string b. */
static int ieq(const char *a, size_t n, const char *b) {
    size_t i;
    if (strlen(b) != n) return 0;
    for (i = 0; i < n; i++) {
        if (lower((unsigned char)a[i]) != b[i]) return 0;
    }
    return 1;
}

/* True when the comma separated list v[0..n) holds the token (lower case). */
static int has_token(const char *v, size_t n, const char *token) {
    size_t i = 0;
    while (i < n) {
        size_t s, e;
        while (i < n && (v[i] == ',' || v[i] == ' ' || v[i] == '\t')) i++;
        s = i;
        while (i < n && v[i] != ',') i++;
        e = i;
        while (e > s && (v[e - 1] == ' ' || v[e - 1] == '\t')) e--;
        if (e > s && ieq(v + s, e - s, token)) return 1;
    }
    return 0;
}

static const char *find_head_end(const char *buf, size_t len) {
    size_t i;
    for (i = 0; i + 4 <= len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') return buf + i;
    }
    return NULL;
}

/* Request line: METHOD SP target SP HTTP/1.x. Returns 0 when valid. */
static int parse_request_line(const char *s, const char *end, ds_http_request *req, int *http11) {
    const char *sp1, *sp2, *q;
    size_t mlen, tlen;
    for (sp1 = s; sp1 < end && *sp1 != ' '; sp1++) {
    }
    if (sp1 == end) return -1;
    for (sp2 = sp1 + 1; sp2 < end && *sp2 != ' '; sp2++) {
    }
    if (sp2 == end) return -1;
    mlen = (size_t)(sp1 - s);
    if (mlen == 0 || mlen >= sizeof req->method) return -1;
    memcpy(req->method, s, mlen);
    req->method[mlen] = '\0';
    for (q = sp1 + 1; q < sp2; q++) {
        if (*q == '?' || *q == '#') break;
    }
    tlen = (size_t)(q - (sp1 + 1));
    if (tlen == 0 || tlen >= sizeof req->path) return -1;
    memcpy(req->path, sp1 + 1, tlen);
    req->path[tlen] = '\0';
    if (end - (sp2 + 1) != 8 || memcmp(sp2 + 1, "HTTP/1.", 7) != 0) return -1;
    if (sp2[8] != '0' && sp2[8] != '1') return -1;
    *http11 = sp2[8] == '1';
    return 0;
}

int ds_http_parse(const char *buf, size_t len, ds_http_request *req) {
    const char *end, *line, *line_end;
    size_t head_len;
    int http11 = 0, conn_upgrade = 0, conn_close = 0, upgrade_ws = 0;

    memset(req, 0, sizeof *req);
    end = find_head_end(buf, len);
    if (!end) return len > DS_HTTP_MAX_HEAD ? -2 : 0;
    head_len = (size_t)(end - buf) + 4;
    if (head_len > DS_HTTP_MAX_HEAD) return -2;

    line = buf;
    line_end = memchr(line, '\r', head_len);
    if (!line_end || parse_request_line(line, line_end, req, &http11) != 0) return -1;
    line = line_end + 2;

    while (line < end) {
        const char *colon, *vs, *ve;
        size_t nlen, vlen;
        line_end = memchr(line, '\r', (size_t)(end + 2 - line));
        if (!line_end) line_end = end;
        colon = memchr(line, ':', (size_t)(line_end - line));
        if (!colon || colon == line) return -1;
        nlen = (size_t)(colon - line);
        vs = colon + 1;
        ve = line_end;
        while (vs < ve && (*vs == ' ' || *vs == '\t')) vs++;
        while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
        vlen = (size_t)(ve - vs);

        if (ieq(line, nlen, "sec-websocket-key")) {
            if (vlen >= sizeof req->ws_key) return -1;
            memcpy(req->ws_key, vs, vlen);
            req->ws_key[vlen] = '\0';
        } else if (ieq(line, nlen, "sec-websocket-version")) {
            int v = 0;
            size_t i;
            for (i = 0; i < vlen && vs[i] >= '0' && vs[i] <= '9' && v < 100000; i++) v = v * 10 + (vs[i] - '0');
            req->ws_version = v;
        } else if (ieq(line, nlen, "upgrade")) {
            if (has_token(vs, vlen, "websocket")) upgrade_ws = 1;
        } else if (ieq(line, nlen, "connection")) {
            if (has_token(vs, vlen, "upgrade")) conn_upgrade = 1;
            if (has_token(vs, vlen, "close")) conn_close = 1;
        }
        line = line_end + 2;
    }
    req->upgrade_websocket = upgrade_ws && conn_upgrade;
    req->keep_alive = http11 && !conn_close;
    return (int)head_len;
}

const char *ds_http_reason(int status) {
    switch (status) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Payload Too Large";
    case 426: return "Upgrade Required";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Unknown";
    }
}

void ds_http_response(ds_buf *out, int status, const char *content_type, const void *body, size_t body_len,
                      const char *extra_headers) {
    ds_buf_printf(out, "HTTP/1.1 %d %s\r\n", status, ds_http_reason(status));
    if (content_type) ds_buf_printf(out, "Content-Type: %s\r\n", content_type);
    ds_buf_printf(out, "Content-Length: %lu\r\n", (unsigned long)body_len);
    ds_buf_puts(out, "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n");
    if (extra_headers) ds_buf_puts(out, extra_headers);
    ds_buf_puts(out, "\r\n");
    ds_buf_put(out, body, body_len);
}
