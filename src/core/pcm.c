/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Conversion of captured float frames to the stereo s16le wire format,
 * level measurement and the test tone.
 */
#include "pcm.h"

#include <math.h>

#define DS_PI 3.14159265358979323846
#define DS_SQRT1_2 0.70710678118654752f

size_t ds_chunk_frames(int sample_rate) {
    return (size_t)sample_rate * DS_CHUNK_MS / 1000;
}

static int16_t to_s16(float v) {
    float x = v * 32768.0f;
    if (!(x == x)) return 0; /* NaN from a broken driver becomes silence */
    if (x >= 32767.0f) return 32767;
    if (x <= -32768.0f) return -32768;
    return (int16_t)floorf(x + 0.5f);
}

static void put_s16(unsigned char *o, int16_t s) {
    uint16_t u = (uint16_t)s;
    o[0] = (unsigned char)(u & 0xFF);
    o[1] = (unsigned char)(u >> 8);
}

size_t ds_pcm_to_wire(const float *in, size_t frames, int channels, unsigned char *out) {
    size_t i;
    for (i = 0; i < frames; i++) {
        const float *f = in + i * (size_t)channels;
        float l, r;
        if (channels <= 1) {
            l = r = f[0];
        } else if (channels == 2) {
            l = f[0];
            r = f[1];
        } else {
            l = f[0];
            r = f[1];
            l += DS_SQRT1_2 * f[2];
            r += DS_SQRT1_2 * f[2];
            /* index 3 is the LFE channel: dropped */
            if (channels > 4) {
                l += DS_SQRT1_2 * f[4];
                r += DS_SQRT1_2 * f[5 < channels ? 5 : 4];
            }
            if (channels > 6) {
                l += DS_SQRT1_2 * f[6];
                r += DS_SQRT1_2 * f[7 < channels ? 7 : 6];
            }
        }
        put_s16(out + 4 * i, to_s16(l));
        put_s16(out + 4 * i + 2, to_s16(r));
    }
    return frames * 4;
}

float ds_pcm_rms(const float *in, size_t n) {
    double sum = 0;
    size_t i;
    if (n == 0) return 0.0f;
    for (i = 0; i < n; i++) sum += (double)in[i] * in[i];
    return (float)sqrt(sum / (double)n);
}

double ds_dbfs(double rms) {
    double db;
    if (!(rms > 1e-5)) return -100.0;
    db = 20.0 * log10(rms);
    return db < -100.0 ? -100.0 : db;
}

double ds_meter_pos(double dbfs) {
    double p = (dbfs + 60.0) / 60.0;
    if (p < 0.0) return 0.0;
    if (p > 1.0) return 1.0;
    return p;
}

void ds_tone_init(ds_tone *t, int sample_rate, double freq, double seconds, double amp) {
    t->sample_rate = sample_rate;
    t->freq = freq;
    t->amp = amp;
    t->total_frames = seconds > 0 ? (size_t)(seconds * sample_rate + 0.5) : 0;
    t->done_frames = 0;
    t->phase = 0.0;
}

size_t ds_tone_fill(ds_tone *t, float *out, size_t frames) {
    size_t n = t->total_frames - t->done_frames, i;
    size_t fade = (size_t)t->sample_rate / 100; /* 10 ms */
    double step = 2.0 * DS_PI * t->freq / t->sample_rate;
    if (n > frames) n = frames;
    if (fade * 2 > t->total_frames) fade = t->total_frames / 2;
    for (i = 0; i < n; i++) {
        size_t pos = t->done_frames + i;
        size_t left = t->total_frames - pos; /* 1 on the last frame */
        double env = 1.0, s;
        if (fade > 0) {
            if (pos < fade) env = (double)pos / (double)fade;
            if (left <= fade) {
                double e = (double)(left - 1) / (double)fade;
                if (e < env) env = e;
            }
        }
        s = t->amp * env * sin(t->phase);
        out[2 * i] = out[2 * i + 1] = (float)s;
        t->phase += step;
        if (t->phase > 2.0 * DS_PI) t->phase -= 2.0 * DS_PI;
    }
    t->done_frames += n;
    return n;
}
