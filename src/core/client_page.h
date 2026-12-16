/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The web page that phones, tablets and laptops open. Its source is
 * web/client.html; the build turns it into a C array with tools/embed.c
 * (build/<os>/gen/client_page.c), so the program carries it inside and
 * serves it without any file next to it. The page contains the text
 * "@VERSION@", which the engine replaces with DOSPEKA_VERSION_STR.
 */
#ifndef DS_CLIENT_PAGE_H
#define DS_CLIENT_PAGE_H

#include <stddef.h>

extern const unsigned char ds_client_page[];
extern const size_t ds_client_page_len;

#endif
