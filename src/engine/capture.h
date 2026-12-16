/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Capturing what the computer plays. Every front end implements this
 * interface with the system's own audio API:
 *   Windows  src/platform/win32/capture_wasapi.c  WASAPI loopback
 *   Linux    src/platform/gtk/capture_pulse.c     monitor source of a sink
 *            (PulseAudio, or PipeWire through its PulseAudio service)
 */
#ifndef DS_CAPTURE_H
#define DS_CAPTURE_H

#include <stddef.h>

typedef struct ds_device {
    char id[512];   /* opaque, stored in the settings; "" = default output */
    char name[256]; /* UTF-8, for the user: "Speakers (Realtek(R) Audio)" */
    int is_default; /* the system's default output right now */
} ds_device;

/* Output devices that can be captured. The first entry is always the
 * pseudo device "Default output" with id "", which follows the system
 * setting (when the user changes the default output, capture moves with
 * it). Returns the count. */
int ds_capture_list(ds_device *out, int max);

typedef struct ds_capture_events {
    void *user;
    /* Called on the capture thread before the first audio of a format,
     * and again when the format or device changes. */
    void (*format)(void *user, int sample_rate, int channels, const char *device_name);
    /* Interleaved float32 frames, -1..1, any channel count. */
    void (*audio)(void *user, const float *frames, size_t count, int channels);
    /* The device went away or failed; capture has stopped (or, for the
     * default output, is waiting for a device to come back). The message
     * is for the user. NULL message: the error has cleared. */
    void (*error)(void *user, const char *message);
} ds_capture_events;

/* Starts capturing device id ("" or NULL for the default output) on a
 * thread of its own, stopping any capture that was running. Returns 1, or
 * 0 with a message in err. */
int ds_capture_start(const char *id, const ds_capture_events *ev, char *err, size_t errlen);

/* Stops capture and waits for its thread. Safe to call when not running. */
void ds_capture_stop(void);

#endif
