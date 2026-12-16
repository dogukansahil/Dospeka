/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Small Win32 helpers shared by the Windows front end: UTF-8 and UTF-16
 * conversion, file and resource access, DPI scaling.
 */
#ifndef DS_WIN32_UTIL_H
#define DS_WIN32_UTIL_H

#include <windows.h>
#include <stddef.h>

#define DS_PATH_MAX 1024

/* Heap-allocated conversions; free() the result. Length -1 = NUL-terminated. */
WCHAR *util_utf8_to_wide(const char *s, int len);
char *util_wide_to_utf8(const WCHAR *s, int len, int *out_len);

/* Conversions into fixed buffers, always terminated (truncated if needed,
 * never in the middle of a character). */
void util_utf8_to_wbuf(const char *s, WCHAR *out, size_t cap);
void util_wide_to_buf(const WCHAR *s, char *out, size_t cap);

int util_file_exists(const WCHAR *path);
/* Full path of this executable ("" when unknown). */
void util_self_path(WCHAR *out, DWORD cap);

/* Loads a resource (RCDATA) as a pointer into the module image. */
const char *util_resource(int id, size_t *len);

/* Writes through a temporary file and renames it over the target. */
int util_write_file_atomic(const WCHAR *path, const void *data, size_t len);

int util_scale(int px, int dpi);

#endif
