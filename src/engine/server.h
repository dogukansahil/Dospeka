/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The streaming server, shared by the Windows and Linux front ends. One
 * network thread serves HTTP and WebSocket on all IPv4 addresses; the
 * capture thread hands it sound with ds_server_push().
 *
 * Routes
 *   GET /           the web page (core/client_page.h), "@VERSION@" filled in
 *   GET /icon.png   the logo at 192 px (favicon, page, lock-screen artwork)
 *   GET /ws         WebSocket upgrade
 *   anything else   404; methods other than GET and HEAD 405
 *
 * WebSocket protocol (server to client; the client sends nothing but
 * control frames)
 *   text    {"type":"config","sampleRate":48000,"channels":2,
 *            "format":"s16le","chunkMs":20,"version":"2.0.0",
 *            "host":"<computer name>","source":"<output device name>"}
 *           first message after the handshake, and again whenever the
 *           source or its sample rate changes. The client rebuilds its
 *           audio graph when sampleRate changes.
 *   binary  one chunk of sound: DS_CHUNK_MS of interleaved stereo s16le
 *           at the configured sample rate.
 *   ping    every 15 s; a client that has sent nothing (not even a pong)
 *           for 45 s is closed.
 * When the source is quiet (Windows loopback delivers nothing while no
 * program plays sound), the server sends silent chunks in the same rhythm,
 * so phones keep their media session (lock screen controls) alive.
 * A client that cannot keep up (more than DS_SERVER_MAX_BACKLOG_MS of sound
 * waiting to be sent) misses whole chunks instead of being disconnected.
 */
#ifndef DS_SERVER_H
#define DS_SERVER_H

#include <stddef.h>

#define DS_SERVER_MAX_CLIENTS 32
#define DS_SERVER_MAX_BACKLOG_MS 400

typedef struct ds_server ds_server;

typedef struct ds_server_info {
    int clients;      /* WebSocket clients listening now */
    int sample_rate;  /* current stream rate, 0 before the first source */
    double level_db;  /* dBFS of the last chunk sent (sound or tone) */
    int has_signal;   /* real sound arrived during the last second */
    int tone_playing; /* test tone in progress */
} ds_server_info;

/* Opens the listening socket on port (all IPv4 addresses) and starts the
 * network thread. host_name is shown on the page. On failure returns NULL
 * and writes a message for the user to err ("Port 8765 is in use by
 * another program."). */
ds_server *ds_server_start(int port, const char *host_name, char *err, size_t errlen);

/* Closes every client (close code 1001), stops the thread and frees. */
void ds_server_stop(ds_server *s);

/* Declares the format of the sound that follows (any thread). Sends a new
 * config message to every client when it changes. */
void ds_server_set_source(ds_server *s, int sample_rate, const char *source_name);

/* Hands over captured sound (any thread, usually the capture thread):
 * frames of interleaved floats with channels channels, at the rate given
 * to ds_server_set_source(). The server converts it to the wire format,
 * cuts it into DS_CHUNK_MS chunks and sends them to every client. Ignored
 * while the test tone plays. */
void ds_server_push(ds_server *s, const float *frames, size_t count, int channels);

/* Plays a 440 Hz tone for 1.2 s on every client instead of the sound. */
void ds_server_test_tone(ds_server *s);

void ds_server_get_info(ds_server *s, ds_server_info *out);

#endif
