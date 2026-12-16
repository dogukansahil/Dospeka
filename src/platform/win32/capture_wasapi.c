/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Capture with WASAPI loopback (src/engine/capture.h). One thread opens the
 * render endpoint in shared loopback mode, converts the mix format to float
 * and hands the frames to the events. It follows the default output when
 * that is selected, and waits for a chosen device that went away.
 */
#define COBJMACROS
#include <windows.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propsys.h>
#include <avrt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "engine/capture.h"
#include "util.h"

/* Our own copies of the identifiers, so no import library has to define them. */
static const GUID ds_clsid_enumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID ds_iid_enumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID ds_iid_audio_client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID ds_iid_capture_client = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const GUID ds_iid_notification = {0x7991EEC9, 0x7E89, 0x4D85, {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}};
static const GUID ds_iid_unknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID ds_subtype_float = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID ds_subtype_pcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const PROPERTYKEY ds_key_friendly_name = {
    {0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

#define BUFFER_HNS 200000 /* 20 ms in 100 ns units */
#define POLL_MS 10        /* loopback events stop while nothing plays */
#define RETRY_MS 2000
#define RETRY_SOON_MS 200

enum { SAMPLE_F32, SAMPLE_F64, SAMPLE_U8, SAMPLE_S16, SAMPLE_S24, SAMPLE_S32 };
enum { SESSION_STOP, SESSION_RESTART, SESSION_RETRY, SESSION_RETRY_SOON };

typedef struct capture_state {
    HANDLE thread;
    HANDLE stop_ev;  /* manual reset: ds_capture_stop */
    HANDLE wake_ev;  /* auto reset: a device notification arrived */
    WCHAR id[512];   /* "" = default output */
    ds_capture_events ev;
    volatile LONG default_changed;
    int error_shown;
    float *buf;
    size_t buf_cap;
} capture_state;

static capture_state g;

/* ------------------------------------------------------------------------ */
/* Device notifications                                                     */
/* ------------------------------------------------------------------------ */

/* A static object: AddRef/Release do not own it. It is registered only
 * while the capture thread runs and unregistered before it ends. */
static HRESULT STDMETHODCALLTYPE nc_query(IMMNotificationClient *self, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &ds_iid_unknown) || IsEqualGUID(riid, &ds_iid_notification)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE nc_addref(IMMNotificationClient *self) { (void)self; return 1; }
static ULONG STDMETHODCALLTYPE nc_release(IMMNotificationClient *self) { (void)self; return 1; }

static void nc_device_event(LPCWSTR id)
{
    if (g.id[0] && id && wcscmp(id, g.id) == 0) SetEvent(g.wake_ev);
}

static HRESULT STDMETHODCALLTYPE nc_state(IMMNotificationClient *self, LPCWSTR id, DWORD state)
{
    (void)self;
    (void)state;
    nc_device_event(id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_added(IMMNotificationClient *self, LPCWSTR id)
{
    (void)self;
    nc_device_event(id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_removed(IMMNotificationClient *self, LPCWSTR id)
{
    (void)self;
    nc_device_event(id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_default(IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR id)
{
    (void)self;
    (void)id;
    /* Only flag it: reopening happens on the capture thread, never inside
     * the callback (which runs on a system thread). */
    if (flow == eRender && (role == eConsole || role == eMultimedia) && !g.id[0]) {
        InterlockedExchange(&g.default_changed, 1);
        SetEvent(g.wake_ev);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_property(IMMNotificationClient *self, LPCWSTR id, const PROPERTYKEY key)
{
    (void)self;
    (void)id;
    (void)key;
    return S_OK;
}

static IMMNotificationClientVtbl nc_vtbl = {nc_query, nc_addref, nc_release, nc_state,
                                            nc_added, nc_removed, nc_default, nc_property};
static IMMNotificationClient nc_object = {&nc_vtbl};

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

static void device_name(IMMDevice *dev, char *out, size_t cap)
{
    IPropertyStore *ps = NULL;
    out[0] = 0;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &ps)) && ps) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &ds_key_friendly_name, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            util_wide_to_buf(pv.pwszVal, out, cap);
        PropVariantClear(&pv);
        IPropertyStore_Release(ps);
    }
    if (!out[0]) snprintf(out, cap, "Sound output");
}

static void report_error(const char *msg)
{
    g.error_shown = 1;
    if (g.ev.error) g.ev.error(g.ev.user, msg);
}

static void clear_error(void)
{
    if (!g.error_shown) return;
    g.error_shown = 0;
    if (g.ev.error) g.ev.error(g.ev.user, NULL);
}

/* Which sample type the mix format uses; -1 when it is not readable. */
static int sample_kind(const WAVEFORMATEX *wf)
{
    int is_float = 0, is_pcm = 0;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *x = (const WAVEFORMATEXTENSIBLE *)wf;
        is_float = IsEqualGUID(&x->SubFormat, &ds_subtype_float);
        is_pcm = IsEqualGUID(&x->SubFormat, &ds_subtype_pcm);
    } else {
        is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        is_pcm = wf->wFormatTag == WAVE_FORMAT_PCM;
    }
    if (is_float && wf->wBitsPerSample == 32) return SAMPLE_F32;
    if (is_float && wf->wBitsPerSample == 64) return SAMPLE_F64;
    if (is_pcm) {
        switch (wf->wBitsPerSample) {
        case 8: return SAMPLE_U8;
        case 16: return SAMPLE_S16;
        case 24: return SAMPLE_S24;
        case 32: return SAMPLE_S32; /* also 24 valid bits, left-justified */
        default: break;
        }
    }
    return -1;
}

static int ensure_buffer(size_t samples)
{
    if (samples <= g.buf_cap) return 1;
    size_t cap = samples < 4096 ? 4096 : samples * 2;
    float *b = (float *)realloc(g.buf, cap * sizeof(float));
    if (!b) return 0;
    g.buf = b;
    g.buf_cap = cap;
    return 1;
}

static void convert(const BYTE *in, size_t samples, int kind, float *out)
{
    size_t i;
    switch (kind) {
    case SAMPLE_F32: memcpy(out, in, samples * sizeof(float)); break;
    case SAMPLE_F64:
        for (i = 0; i < samples; i++) {
            double d;
            memcpy(&d, in + i * 8, 8);
            out[i] = (float)d;
        }
        break;
    case SAMPLE_U8:
        for (i = 0; i < samples; i++) out[i] = ((float)in[i] - 128.0f) / 128.0f;
        break;
    case SAMPLE_S16:
        for (i = 0; i < samples; i++) {
            int16_t v;
            memcpy(&v, in + i * 2, 2);
            out[i] = (float)v / 32768.0f;
        }
        break;
    case SAMPLE_S24:
        for (i = 0; i < samples; i++) {
            const BYTE *p = in + i * 3;
            int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
            out[i] = (float)((double)v / 2147483648.0);
        }
        break;
    default:
        for (i = 0; i < samples; i++) {
            int32_t v;
            memcpy(&v, in + i * 4, 4);
            out[i] = (float)((double)v / 2147483648.0);
        }
        break;
    }
}

/* Waits for stop or a device notification; returns 1 when stopping. */
static int wait_retry(int ms)
{
    HANDLE hs[2] = {g.stop_ev, g.wake_ev};
    DWORD r = WaitForMultipleObjects(2, hs, FALSE, (DWORD)ms);
    return r == WAIT_OBJECT_0;
}

/* ------------------------------------------------------------------------ */
/* One capture session: open, stream until something changes, close        */
/* ------------------------------------------------------------------------ */

static IMMDevice *open_device(IMMDeviceEnumerator *en, char *name, size_t cap)
{
    IMMDevice *dev = NULL;
    name[0] = 0;
    if (!g.id[0]) {
        if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev)) || !dev) {
            report_error("No sound output is available. Waiting for one.");
            return NULL;
        }
        device_name(dev, name, cap);
        return dev;
    }
    if (FAILED(IMMDeviceEnumerator_GetDevice(en, g.id, &dev)) || !dev) {
        report_error("The chosen sound output is not available. Waiting for it to come back.");
        return NULL;
    }
    device_name(dev, name, cap);
    DWORD state = 0;
    if (FAILED(IMMDevice_GetState(dev, &state)) || state != DEVICE_STATE_ACTIVE) {
        char msg[400];
        snprintf(msg, sizeof msg, "%s is not connected. Waiting for it to come back.", name);
        report_error(msg);
        IMMDevice_Release(dev);
        return NULL;
    }
    return dev;
}

static int run_session(IMMDeviceEnumerator *en, HANDLE audio_ev)
{
    char name[256], msg[512];
    IMMDevice *dev = NULL;
    IAudioClient *ac = NULL;
    IAudioCaptureClient *cc = NULL;
    WAVEFORMATEX *wf = NULL;
    int result = SESSION_RETRY, started = 0, use_event = 1;
    HRESULT hr;

    InterlockedExchange(&g.default_changed, 0);
    dev = open_device(en, name, sizeof name);
    if (!dev) return SESSION_RETRY;

    hr = IMMDevice_Activate(dev, &ds_iid_audio_client, CLSCTX_ALL, NULL, (void **)&ac);
    if (FAILED(hr) || !ac) goto failed;
    hr = IAudioClient_GetMixFormat(ac, &wf);
    if (FAILED(hr) || !wf) goto failed;
    int kind = sample_kind(wf);
    int channels = wf->nChannels, rate = (int)wf->nSamplesPerSec, align = wf->nBlockAlign;
    if (kind < 0 || channels < 1 || rate < 8000 || align < 1) {
        snprintf(msg, sizeof msg, "%s uses a sound format Dospeka cannot read.", name);
        report_error(msg);
        goto done;
    }
    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 BUFFER_HNS, 0, wf, NULL);
    if (FAILED(hr)) {
        /* Some systems refuse event-driven loopback: poll instead (a fresh
         * client is needed after a failed Initialize). */
        IAudioClient_Release(ac);
        ac = NULL;
        use_event = 0;
        hr = IMMDevice_Activate(dev, &ds_iid_audio_client, CLSCTX_ALL, NULL, (void **)&ac);
        if (FAILED(hr) || !ac) goto failed;
        hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, BUFFER_HNS * 5, 0, wf, NULL);
        if (FAILED(hr)) goto failed;
    }
    if (use_event && FAILED(IAudioClient_SetEventHandle(ac, audio_ev))) use_event = 0;
    hr = IAudioClient_GetService(ac, &ds_iid_capture_client, (void **)&cc);
    if (FAILED(hr) || !cc) goto failed;
    hr = IAudioClient_Start(ac);
    if (FAILED(hr)) goto failed;
    started = 1;

    if (g.ev.format) g.ev.format(g.ev.user, rate, channels, name);
    clear_error();

    for (;;) {
        HANDLE hs[3] = {g.stop_ev, g.wake_ev, audio_ev};
        DWORD r = WaitForMultipleObjects(use_event ? 3 : 2, hs, FALSE, POLL_MS);
        if (r == WAIT_OBJECT_0) {
            result = SESSION_STOP;
            break;
        }
        if (r == WAIT_OBJECT_0 + 1 && InterlockedExchange(&g.default_changed, 0)) {
            result = SESSION_RESTART;
            break;
        }
        /* Drain everything that is waiting, event or not. */
        UINT32 packet = 0;
        hr = IAudioCaptureClient_GetNextPacketSize(cc, &packet);
        while (SUCCEEDED(hr) && packet > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = IAudioCaptureClient_GetBuffer(cc, &data, &frames, &flags, NULL, NULL);
            if (FAILED(hr)) break;
            if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
            size_t samples = (size_t)frames * (size_t)channels;
            if (frames > 0 && ensure_buffer(samples)) {
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) memset(g.buf, 0, samples * sizeof(float));
                else convert(data, samples, kind, g.buf);
                if (g.ev.audio) g.ev.audio(g.ev.user, g.buf, frames, channels);
            }
            hr = IAudioCaptureClient_ReleaseBuffer(cc, frames);
            if (FAILED(hr)) break;
            hr = IAudioCaptureClient_GetNextPacketSize(cc, &packet);
        }
        if (FAILED(hr)) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                if (g.id[0]) {
                    snprintf(msg, sizeof msg, "%s was disconnected. Waiting for it to come back.", name);
                    report_error(msg);
                    result = SESSION_RETRY;
                } else {
                    /* the default output changes right after; follow it
                     * quietly unless reopening fails */
                    result = SESSION_RETRY_SOON;
                }
            } else {
                snprintf(msg, sizeof msg, "Capturing %s stopped (error 0x%08lX). Trying again.", name, (unsigned long)hr);
                report_error(msg);
                result = SESSION_RETRY;
            }
            break;
        }
    }
    goto done;

failed:
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED && !g.id[0]) {
        result = SESSION_RETRY_SOON;
    } else {
        snprintf(msg, sizeof msg, "Could not capture %s (error 0x%08lX). Trying again.", name, (unsigned long)hr);
        report_error(msg);
        result = SESSION_RETRY;
    }
done:
    if (started) IAudioClient_Stop(ac);
    if (cc) IAudioCaptureClient_Release(cc);
    if (ac) IAudioClient_Release(ac);
    if (wf) CoTaskMemFree(wf);
    IMMDevice_Release(dev);
    return result;
}

static DWORD WINAPI capture_thread(void *arg)
{
    (void)arg;
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task_index = 0;
    HANDLE task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);
    HANDLE audio_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    IMMDeviceEnumerator *en = NULL;
    int registered = 0;

    if (FAILED(CoCreateInstance(&ds_clsid_enumerator, NULL, CLSCTX_ALL, &ds_iid_enumerator, (void **)&en)) || !en) {
        report_error("Windows audio is not available.");
        WaitForSingleObject(g.stop_ev, INFINITE);
    } else {
        registered = SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(en, &nc_object));
        int soon_tries = 0;
        for (;;) {
            int r = run_session(en, audio_ev);
            if (r == SESSION_STOP) break;
            if (r == SESSION_RESTART) {
                soon_tries = 0;
                continue;
            }
            if (r == SESSION_RETRY_SOON && soon_tries++ < 10) {
                if (wait_retry(RETRY_SOON_MS)) break;
                continue;
            }
            if (r == SESSION_RETRY_SOON) report_error("The sound output was disconnected. Waiting for one.");
            soon_tries = 0;
            if (wait_retry(RETRY_MS)) break;
        }
        if (registered) IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(en, &nc_object);
        IMMDeviceEnumerator_Release(en);
    }
    if (audio_ev) CloseHandle(audio_ev);
    if (task) AvRevertMmThreadCharacteristics(task);
    free(g.buf);
    g.buf = NULL;
    g.buf_cap = 0;
    if (SUCCEEDED(init)) CoUninitialize();
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Interface                                                                */
/* ------------------------------------------------------------------------ */

int ds_capture_list(ds_device *out, int max)
{
    int n = 0;
    if (max <= 0) return 0;
    memset(&out[0], 0, sizeof out[0]);
    snprintf(out[0].name, sizeof out[0].name, "Default output");
    n = 1;

    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *en = NULL;
    if (SUCCEEDED(CoCreateInstance(&ds_clsid_enumerator, NULL, CLSCTX_ALL, &ds_iid_enumerator, (void **)&en)) && en) {
        WCHAR *default_id = NULL;
        IMMDevice *def = NULL;
        if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &def)) && def) {
            IMMDevice_GetId(def, &default_id);
            IMMDevice_Release(def);
        }
        IMMDeviceCollection *col = NULL;
        if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            IMMDeviceCollection_GetCount(col, &count);
            for (UINT i = 0; i < count && n < max; i++) {
                IMMDevice *dev = NULL;
                WCHAR *id = NULL;
                if (FAILED(IMMDeviceCollection_Item(col, i, &dev)) || !dev) continue;
                if (SUCCEEDED(IMMDevice_GetId(dev, &id)) && id) {
                    ds_device *d = &out[n++];
                    memset(d, 0, sizeof *d);
                    util_wide_to_buf(id, d->id, sizeof d->id);
                    device_name(dev, d->name, sizeof d->name);
                    d->is_default = default_id && wcscmp(id, default_id) == 0;
                    CoTaskMemFree(id);
                }
                IMMDevice_Release(dev);
            }
            IMMDeviceCollection_Release(col);
        }
        if (default_id) CoTaskMemFree(default_id);
        IMMDeviceEnumerator_Release(en);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return n;
}

int ds_capture_start(const char *id, const ds_capture_events *ev, char *err, size_t errlen)
{
    ds_capture_stop();
    memset(&g, 0, sizeof g);
    util_utf8_to_wbuf(id ? id : "", g.id, 512);
    if (ev) g.ev = *ev;
    g.stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    g.wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g.stop_ev && g.wake_ev) g.thread = CreateThread(NULL, 0, capture_thread, NULL, 0, NULL);
    if (!g.thread) {
        if (g.stop_ev) CloseHandle(g.stop_ev);
        if (g.wake_ev) CloseHandle(g.wake_ev);
        g.stop_ev = g.wake_ev = NULL;
        if (err && errlen) snprintf(err, errlen, "Could not start sound capture.");
        return 0;
    }
    return 1;
}

void ds_capture_stop(void)
{
    if (!g.thread) return;
    SetEvent(g.stop_ev);
    WaitForSingleObject(g.thread, INFINITE);
    CloseHandle(g.thread);
    CloseHandle(g.stop_ev);
    CloseHandle(g.wake_ev);
    g.thread = g.stop_ev = g.wake_ev = NULL;
}
