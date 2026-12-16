/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * A tiny test harness shared by the test files.
 */
#ifndef DS_CHECK_H
#define DS_CHECK_H

#include <stdio.h>
#include <string.h>

extern int ds_checks, ds_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ds_checks++;                                                             \
        if (!(cond)) {                                                           \
            ds_failures++;                                                       \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

#define CHECK_STR(a, b)                                                                  \
    do {                                                                                 \
        const char *ds_a_ = (a), *ds_b_ = (b);                                           \
        ds_checks++;                                                                     \
        if (strcmp(ds_a_, ds_b_) != 0) {                                                 \
            ds_failures++;                                                               \
            fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n", __FILE__, __LINE__, ds_b_, ds_a_); \
        }                                                                                \
    } while (0)

/* Each test file provides one of these; tests/test_main.c calls them. */
void test_core(void);   /* tests/test_core.c: buffers, base64, SHA-1, HTTP, WebSocket, PCM, PNG, icon */
void test_qr(void);     /* tests/test_qr.c */
void test_engine(void); /* tests/test_engine.c: server over a real loopback socket */

#endif
