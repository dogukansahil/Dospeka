/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Small Win32 helpers shared by the Windows front end.
 */
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

WCHAR *util_utf8_to_wide(const char *s, int len)
{
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, NULL, 0);
    if (n < 0) n = 0;
    WCHAR *w = (WCHAR *)malloc(((size_t)n + 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (n) MultiByteToWideChar(CP_UTF8, 0, s, len, w, n);
    w[n] = 0;
    return w;
}

char *util_wide_to_utf8(const WCHAR *s, int len, int *out_len)
{
    if (!s) s = L"";
    int n = WideCharToMultiByte(CP_UTF8, 0, s, len, NULL, 0, NULL, NULL);
    if (n < 0) n = 0;
    char *u = (char *)malloc((size_t)n + 1);
    if (!u) return NULL;
    if (n) WideCharToMultiByte(CP_UTF8, 0, s, len, u, n, NULL, NULL);
    u[n] = 0;
    if (len == -1 && n > 0) n--; /* the terminator was counted */
    if (out_len) *out_len = n;
    return u;
}

void util_utf8_to_wbuf(const char *s, WCHAR *out, size_t cap)
{
    if (!cap) return;
    out[0] = 0;
    if (!s || !*s) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n == 0) {
        /* too long: convert into a heap copy and cut at a whole character */
        WCHAR *w = util_utf8_to_wide(s, -1);
        if (!w) return;
        size_t k = cap - 1;
        if (k > 0 && w[k - 1] >= 0xD800 && w[k - 1] <= 0xDBFF) k--;
        wmemcpy(out, w, k);
        out[k] = 0;
        free(w);
    }
}

void util_wide_to_buf(const WCHAR *s, char *out, size_t cap)
{
    if (!cap) return;
    out[0] = 0;
    if (!s || !*s) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
    if (n == 0) {
        char *u = util_wide_to_utf8(s, -1, NULL);
        if (!u) return;
        size_t k = cap - 1;
        while (k > 0 && ((unsigned char)u[k] & 0xC0) == 0x80) k--; /* do not split a sequence */
        memcpy(out, u, k);
        out[k] = 0;
        free(u);
    }
}

int util_file_exists(const WCHAR *path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void util_self_path(WCHAR *out, DWORD cap)
{
    DWORD n = GetModuleFileNameW(NULL, out, cap);
    if (n == 0 || n >= cap) out[0] = 0;
}

const char *util_resource(int id, size_t *len)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return NULL;
    HGLOBAL g = LoadResource(NULL, r);
    if (!g) return NULL;
    *len = SizeofResource(NULL, r);
    return (const char *)LockResource(g);
}

int util_write_file_atomic(const WCHAR *path, const void *data, size_t len)
{
    size_t pl = wcslen(path);
    WCHAR *tmp = (WCHAR *)malloc((pl + 16) * sizeof(WCHAR));
    if (!tmp) return 0;
    wcscpy(tmp, path);
    wcscat(tmp, L".dospeka-tmp");
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        free(tmp);
        return 0;
    }
    const char *p = (const char *)data;
    size_t done = 0;
    int ok = 1;
    while (done < len) {
        DWORD chunk = (DWORD)((len - done) > 0x10000000 ? 0x10000000 : (len - done)), w = 0;
        if (!WriteFile(h, p + done, chunk, &w, NULL) || w == 0) {
            ok = 0;
            break;
        }
        done += w;
    }
    if (ok) ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp);
    free(tmp);
    return ok;
}

int util_scale(int px, int dpi)
{
    return MulDiv(px, dpi, 96);
}
