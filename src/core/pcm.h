/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Sample handling for the stream. Capture delivers interleaved float32
 * frames with any channel count; clients always receive interleaved
 * stereo signed 16-bit little-endian PCM (the "wire format").
 */
#ifndef DS_PCM_H
#define DS_PCM_H

#include <stddef.h>
#include <stdint.h>

#define DS_WIRE_CHANNELS 2
#define DS_CHUNK_MS 20 /* one network message carries this much sound */

/* Frames per chunk at a sample rate (960 at 48 kHz). */
size_t ds_chunk_frames(int sample_rate);

/* Converts frames of in (channels interleaved floats in -1..1) to stereo
 * s16 little-endian bytes in out (4 bytes per frame) and returns the
 * number of bytes written. Mono is copied to both sides; 3 or more
 * channels are downmixed: front left/right at full level, centre and the
 * rear/side pairs at -3 dB, LFE dropped (channel order as in WAVE:
 * FL FR FC LFE BL BR SL SR). Values are clamped and rounded, not wrapped. */
size_t ds_pcm_to_wire(const float *in, size_t frames, int channels, unsigned char *out);

/* Root mean square of n interleaved float samples (0 for n == 0). */
float ds_pcm_rms(const float *in, size_t n);

/* RMS as dBFS, with a floor of -100 dB for silence. */
double ds_dbfs(double rms);

/* Fills a 0..1 meter position from dBFS: -60 dB and below is 0, 0 dB is 1. */
double ds_meter_pos(double dbfs);

/* Test tone: a sine with short fades so it never clicks. */
typedef struct ds_tone {
    int sample_rate;
    double freq;
    double amp;           /* peak level, 0..1 */
    size_t total_frames;
    size_t done_frames;
    double phase;
} ds_tone;

void ds_tone_init(ds_tone *t, int sample_rate, double freq, double seconds, double amp);

/* Writes up to frames stereo float frames to out (2 floats per frame) and
 * returns how many were written; 0 when the tone has ended. */
size_t ds_tone_fill(ds_tone *t, float *out, size_t frames);

#endif
