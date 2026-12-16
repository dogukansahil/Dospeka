/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Capture on Linux: records the monitor source of an output (sink) with the
 * libpulse threaded main loop, which talks to PulseAudio or to PipeWire
 * through pipewire-pulse. The loop thread is the capture thread of
 * capture.h. It follows the server's default sink for "Default output",
 * waits for a chosen sink that went away, and reconnects when the sound
 * server restarts.
 */
#include "engine/capture.h"
#include "engine/os.h"

#include <pulse/pulseaudio.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FRAG_USEC 20000 /* one network chunk; keeps latency low */
#define MAX_CHANNELS 8
#define RETRY_MS 2000

static const char *const MSG_NO_OUTPUT = "No sound output found. Waiting for one.";
static const char *const MSG_GONE = "The selected output is not connected. Waiting for it.";
static const char *const MSG_LOST = "Lost the connection to the sound system. Reconnecting.";
static const char *const MSG_STREAM = "Could not capture this output. Trying again.";

static struct {
    pa_threaded_mainloop *ml;
    pa_context *ctx;
    pa_stream *stream;
    pa_time_event *timer;
    ds_capture_events ev;
    char want[512];  /* "" follows the default sink */
    char sink[512];  /* sink of the open stream */
    char desc[256];
    int rate, channels;
    unsigned seq;     /* answers to an older query are ignored */
    int initial;      /* ds_capture_start is waiting for the context */
    int ctx_dead;     /* context failed; the timer replaces it */
    int error_shown;
    char last_error[256];
} g;

static void pick_sink(void);
static void ctx_connect(void);

static void report_error(const char *msg)
{
    if (!msg) {
        if (g.error_shown && g.ev.error) g.ev.error(g.ev.user, NULL);
        g.error_shown = 0;
        g.last_error[0] = 0;
        return;
    }
    if (g.error_shown && !strcmp(g.last_error, msg)) return;
    g.error_shown = 1;
    snprintf(g.last_error, sizeof g.last_error, "%s", msg);
    if (g.ev.error) g.ev.error(g.ev.user, msg);
}

static void drop_stream(void)
{
    if (!g.stream) return;
    pa_stream_set_state_callback(g.stream, NULL, NULL);
    pa_stream_set_read_callback(g.stream, NULL, NULL);
    pa_stream_disconnect(g.stream);
    pa_stream_unref(g.stream);
    g.stream = NULL;
    g.sink[0] = 0;
}

static void timer_cb(pa_mainloop_api *api, pa_time_event *e, const struct timeval *tv, void *user)
{
    (void)e;
    (void)tv;
    (void)user;
    api->time_free(g.timer);
    g.timer = NULL;
    if (g.ctx_dead) {
        /* Freed here, not in its own state callback. */
        pa_context_set_state_callback(g.ctx, NULL, NULL);
        pa_context_set_subscribe_callback(g.ctx, NULL, NULL);
        pa_context_unref(g.ctx);
        g.ctx = NULL;
        g.ctx_dead = 0;
    }
    if (!g.ctx)
        ctx_connect();
    else
        pick_sink();
}

static void schedule(int ms)
{
    pa_mainloop_api *api = pa_threaded_mainloop_get_api(g.ml);
    struct timeval tv;
    pa_gettimeofday(&tv);
    pa_timeval_add(&tv, (pa_usec_t)ms * PA_USEC_PER_MSEC);
    if (g.timer)
        api->time_restart(g.timer, &tv);
    else
        g.timer = api->time_new(api, &tv, timer_cb, NULL);
}

static void emit_silence(size_t frames, int channels)
{
    static const float zero[2048];
    size_t per = sizeof zero / sizeof zero[0] / (size_t)channels;
    while (frames > 0 && g.ev.audio) {
        size_t n = frames < per ? frames : per;
        g.ev.audio(g.ev.user, zero, n, channels);
        frames -= n;
    }
}

static void stream_read_cb(pa_stream *s, size_t nbytes, void *user)
{
    (void)nbytes;
    (void)user;
    if (s != g.stream) return;
    size_t frame_bytes = sizeof(float) * (size_t)g.channels;
    while (pa_stream_readable_size(s) > 0) {
        const void *data = NULL;
        size_t n = 0;
        if (pa_stream_peek(s, &data, &n) < 0 || n == 0) break;
        if (data) {
            if (g.ev.audio) g.ev.audio(g.ev.user, (const float *)data, n / frame_bytes, g.channels);
        } else {
            emit_silence(n / frame_bytes, g.channels); /* a hole in the buffer */
        }
        pa_stream_drop(s);
    }
}

static void stream_state_cb(pa_stream *s, void *user)
{
    (void)user;
    if (s != g.stream) return;
    pa_stream_state_t st = pa_stream_get_state(s);
    if (st == PA_STREAM_READY) {
        if (g.ev.format) g.ev.format(g.ev.user, g.rate, g.channels, g.desc);
        report_error(NULL);
    } else if (st == PA_STREAM_FAILED || st == PA_STREAM_TERMINATED) {
        /* With PA_STREAM_DONT_MOVE the server ends the stream when its
           sink goes away instead of moving it elsewhere. */
        drop_stream();
        report_error(g.want[0] ? MSG_GONE : MSG_NO_OUTPUT);
        schedule(RETRY_MS / 2);
    }
}

static void open_stream(const pa_sink_info *i)
{
    drop_stream();
    int rate = i->sample_spec.rate ? (int)i->sample_spec.rate : 48000;
    int ch = i->sample_spec.channels ? i->sample_spec.channels : 2;
    if (ch > MAX_CHANNELS) ch = MAX_CHANNELS;

    pa_sample_spec spec;
    spec.format = PA_SAMPLE_FLOAT32LE;
    spec.rate = (uint32_t)rate;
    spec.channels = (uint8_t)ch;
    /* WAVE channel order is what ds_pcm_to_wire downmixes from; the server
       remaps to it. */
    pa_channel_map map;
    pa_channel_map_init_extend(&map, (unsigned)ch, PA_CHANNEL_MAP_WAVEEX);

    pa_proplist *pl = pa_proplist_new();
    pa_proplist_sets(pl, PA_PROP_MEDIA_ROLE, "music");
    pa_stream *s = pa_stream_new_with_proplist(g.ctx, "Sound for listeners", &spec, &map, pl);
    pa_proplist_free(pl);
    if (!s) {
        report_error(MSG_STREAM);
        schedule(RETRY_MS);
        return;
    }
    pa_buffer_attr attr;
    attr.maxlength = (uint32_t)-1;
    attr.tlength = (uint32_t)-1;
    attr.prebuf = (uint32_t)-1;
    attr.minreq = (uint32_t)-1;
    attr.fragsize = (uint32_t)pa_usec_to_bytes(FRAG_USEC, &spec);

    g.stream = s;
    g.rate = rate;
    g.channels = ch;
    snprintf(g.sink, sizeof g.sink, "%s", i->name);
    snprintf(g.desc, sizeof g.desc, "%s", i->description && *i->description ? i->description : i->name);
    pa_stream_set_state_callback(s, stream_state_cb, NULL);
    pa_stream_set_read_callback(s, stream_read_cb, NULL);
    char monitor[600];
    if (i->monitor_source_name && *i->monitor_source_name)
        snprintf(monitor, sizeof monitor, "%s", i->monitor_source_name);
    else
        snprintf(monitor, sizeof monitor, "%s.monitor", i->name);
    if (pa_stream_connect_record(s, monitor, &attr, PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE) < 0) {
        drop_stream();
        report_error(MSG_STREAM);
        schedule(RETRY_MS);
    }
}

static int stale(void *user) { return (unsigned)(uintptr_t)user != g.seq; }

static void sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *user)
{
    (void)c;
    if (stale(user)) return;
    if (eol < 0) { /* no such sink */
        drop_stream();
        report_error(g.want[0] ? MSG_GONE : MSG_NO_OUTPUT);
        return;
    }
    if (eol > 0 || !i) return;
    if (g.stream && !strcmp(i->name, g.sink)) return;
    open_stream(i);
}

static void server_cb(pa_context *c, const pa_server_info *i, void *user)
{
    if (stale(user)) return;
    const char *name = i ? i->default_sink_name : NULL;
    if (!name || !*name) {
        drop_stream();
        report_error(MSG_NO_OUTPUT);
        return;
    }
    if (g.stream && !strcmp(name, g.sink)) return;
    pa_operation *op = pa_context_get_sink_info_by_name(c, name, sink_cb, user);
    if (op) pa_operation_unref(op);
}

/* Finds the sink to capture and opens it if it is not the one open now. */
static void pick_sink(void)
{
    if (!g.ctx || g.ctx_dead || pa_context_get_state(g.ctx) != PA_CONTEXT_READY) return;
    void *tag = (void *)(uintptr_t)++g.seq;
    pa_operation *op = g.want[0] ? pa_context_get_sink_info_by_name(g.ctx, g.want, sink_cb, tag)
                                 : pa_context_get_server_info(g.ctx, server_cb, tag);
    if (op) pa_operation_unref(op);
}

static void subscribe_cb(pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *user)
{
    (void)c;
    (void)idx;
    (void)user;
    unsigned fac = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    unsigned type = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    /* Sink "change" events (volume, mute) are frequent and never matter. */
    if (fac == PA_SUBSCRIPTION_EVENT_SERVER && !g.want[0])
        pick_sink(); /* the default sink may have changed */
    else if (fac == PA_SUBSCRIPTION_EVENT_SINK && type != PA_SUBSCRIPTION_EVENT_CHANGE)
        pick_sink(); /* a sink came or went */
}

static void ctx_state_cb(pa_context *c, void *user)
{
    (void)user;
    pa_context_state_t st = pa_context_get_state(c);
    if (st == PA_CONTEXT_READY) {
        pa_context_set_subscribe_callback(c, subscribe_cb, NULL);
        pa_operation *op = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER, NULL, NULL);
        if (op) pa_operation_unref(op);
        pick_sink();
    } else if (!PA_CONTEXT_IS_GOOD(st) && !g.initial && !g.ctx_dead) {
        drop_stream();
        g.ctx_dead = 1;
        report_error(MSG_LOST);
        schedule(RETRY_MS);
    }
    pa_threaded_mainloop_signal(g.ml, 0);
}

static pa_context *new_context(pa_mainloop_api *api)
{
    pa_proplist *pl = pa_proplist_new();
    pa_proplist_sets(pl, PA_PROP_APPLICATION_NAME, "Dospeka");
    pa_proplist_sets(pl, PA_PROP_APPLICATION_ID, "io.github.dogukansahil.Dospeka");
    pa_proplist_sets(pl, PA_PROP_APPLICATION_ICON_NAME, "dospeka");
    pa_context *c = pa_context_new_with_proplist(api, "Dospeka", pl);
    pa_proplist_free(pl);
    return c;
}

static void ctx_connect(void)
{
    g.ctx = new_context(pa_threaded_mainloop_get_api(g.ml));
    if (!g.ctx) {
        schedule(RETRY_MS);
        return;
    }
    pa_context_set_state_callback(g.ctx, ctx_state_cb, NULL);
    if (pa_context_connect(g.ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        pa_context_set_state_callback(g.ctx, NULL, NULL);
        pa_context_unref(g.ctx);
        g.ctx = NULL;
        if (!g.initial) schedule(RETRY_MS);
    }
}

void ds_capture_stop(void)
{
    if (!g.ml) return;
    pa_threaded_mainloop_lock(g.ml);
    if (g.timer) {
        pa_threaded_mainloop_get_api(g.ml)->time_free(g.timer);
        g.timer = NULL;
    }
    drop_stream();
    if (g.ctx) {
        pa_context_set_state_callback(g.ctx, NULL, NULL);
        pa_context_set_subscribe_callback(g.ctx, NULL, NULL);
        pa_context_disconnect(g.ctx);
        pa_context_unref(g.ctx);
        g.ctx = NULL;
    }
    pa_threaded_mainloop_unlock(g.ml);
    pa_threaded_mainloop_stop(g.ml);
    pa_threaded_mainloop_free(g.ml);
    memset(&g, 0, sizeof g);
}

int ds_capture_start(const char *id, const ds_capture_events *ev, char *err, size_t errlen)
{
    ds_capture_stop();
    if (err && errlen) err[0] = 0;
    g.ev = *ev;
    snprintf(g.want, sizeof g.want, "%s", id ? id : "");
    g.ml = pa_threaded_mainloop_new();
    if (!g.ml || pa_threaded_mainloop_start(g.ml) < 0) {
        if (g.ml) pa_threaded_mainloop_free(g.ml);
        memset(&g, 0, sizeof g);
        if (err) snprintf(err, errlen, "Could not start sound capture.");
        return 0;
    }
    pa_threaded_mainloop_lock(g.ml);
    g.initial = 1;
    ctx_connect();
    int ready = 0;
    while (g.ctx) {
        pa_context_state_t st = pa_context_get_state(g.ctx);
        if (st == PA_CONTEXT_READY) {
            ready = 1;
            break;
        }
        if (!PA_CONTEXT_IS_GOOD(st)) break;
        pa_threaded_mainloop_wait(g.ml);
    }
    g.initial = 0;
    pa_threaded_mainloop_unlock(g.ml);
    if (!ready) {
        ds_capture_stop();
        if (err) snprintf(err, errlen, "Could not connect to the sound system (PulseAudio or PipeWire).");
        return 0;
    }
    return 1;
}

/* ---- listing, on a short-lived context of its own ----------------------- */

typedef struct {
    ds_device *out;
    int max, n;
    int done;
    char def[512];
} list_state;

static void list_sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *user)
{
    (void)c;
    list_state *ls = user;
    if (eol != 0 || !i) {
        ls->done = 1;
        return;
    }
    if (ls->n >= ls->max) return;
    ds_device *d = &ls->out[ls->n++];
    snprintf(d->id, sizeof d->id, "%s", i->name);
    snprintf(d->name, sizeof d->name, "%s", i->description && *i->description ? i->description : i->name);
    d->is_default = !strcmp(i->name, ls->def);
}

static void list_server_cb(pa_context *c, const pa_server_info *i, void *user)
{
    list_state *ls = user;
    if (i && i->default_sink_name) snprintf(ls->def, sizeof ls->def, "%s", i->default_sink_name);
    pa_operation *op = pa_context_get_sink_info_list(c, list_sink_cb, ls);
    if (op)
        pa_operation_unref(op);
    else
        ls->done = 1;
}

int ds_capture_list(ds_device *out, int max)
{
    if (max < 1) return 0;
    memset(&out[0], 0, sizeof out[0]);
    snprintf(out[0].name, sizeof out[0].name, "Default output");
    list_state ls;
    memset(&ls, 0, sizeof ls);
    ls.out = out;
    ls.max = max;
    ls.n = 1;

    pa_mainloop *m = pa_mainloop_new();
    if (!m) return 1;
    pa_context *c = new_context(pa_mainloop_get_api(m));
    if (c && pa_context_connect(c, NULL, PA_CONTEXT_NOFLAGS, NULL) >= 0) {
        uint64_t deadline = ds_now_ms() + 3000;
        int asked = 0;
        while (!ls.done && ds_now_ms() < deadline) {
            pa_context_state_t st = pa_context_get_state(c);
            if (!PA_CONTEXT_IS_GOOD(st)) break;
            if (st == PA_CONTEXT_READY && !asked) {
                pa_operation *op = pa_context_get_server_info(c, list_server_cb, &ls);
                if (!op) break;
                pa_operation_unref(op);
                asked = 1;
            }
            if (pa_mainloop_prepare(m, 50000) < 0 || pa_mainloop_poll(m) < 0 || pa_mainloop_dispatch(m) < 0) break;
        }
        pa_context_disconnect(c);
    }
    if (c) pa_context_unref(c);
    pa_mainloop_free(m);
    return ls.n;
}
