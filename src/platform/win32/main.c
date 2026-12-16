/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Windows front end: one fixed-size window drawn entirely by this file
 * (double-buffered GDI, shapes as anti-aliased signed distance functions),
 * the wiring from capture to the streaming server, single instance, the
 * command line, autostart and the migration from 1.0.1.
 */
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "core/icon.h"
#include "core/pcm.h"
#include "core/qr.h"
#include "engine/capture.h"
#include "engine/netif.h"
#include "engine/os.h"
#include "engine/server.h"
#include "version.h"

#include "install.h"
#include "resource.h"
#include "settings.h"
#include "util.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define DWMWA_CAPTION_COLOR_ 35
#define DWMWA_TEXT_COLOR_ 36

#define WINDOW_CLASS L"DospekaWindow"
#define INSTANCE_MUTEX L"Local\\Dospeka.Instance"
#define VERSION_W L"" DOSPEKA_VERSION_STR
#define URL_W L"" DOSPEKA_URL
#define WM_APP_SHOW (WM_APP + 1)

#define TIMER_TICK 1
#define TICK_MS 60
#define NET_SCAN_TICKS 83 /* about 5 s */
#define COPIED_MS 1500

/* Window size in logical (96 DPI) pixels: a landscape window with the join
 * card on the left and the controls and status on the right. */
#define WIN_W 680
#define WIN_H 376

#define MAX_DEVICES 64
#define MAX_NETS 32

enum { C_MENU, C_SOURCE, C_NETWORK, C_COPY, C_TONE, C_RETRY, C_COUNT };

enum {
    IDM_AUTOSTART = 100,
    IDM_MINIMIZE,
    IDM_INSTALL,
    IDM_UNINSTALL,
    IDM_WEBSITE,
    IDM_ABOUT,
    IDM_LIST_FIRST = 1000
};

typedef struct palette {
    COLORREF bg, surface, surface_hover, surface_press, border, text, muted, accent, error;
    COLORREF primary, primary_hover, primary_press, on_primary;
} palette;

/* ------------------------------------------------------------------------ */
/* State                                                                    */
/* ------------------------------------------------------------------------ */

static HINSTANCE g_inst;
static HWND g_hwnd;
static int g_dpi = 96;
static int g_dark;
static palette P;
static app_settings S;
static int g_port = DOSPEKA_DEFAULT_PORT;
static int g_launch_installed; /* hand over to the installed copy on exit */

static HFONT f_title, f_ver, f_label, f_body, f_btn, f_mono, f_mono_small, f_head, f_small;
static HBITMAP g_logo;
static int g_logo_size;

static RECT g_rc[C_COUNT];
static RECT rc_logo, rc_title, rc_lbl_source, rc_lbl_net, rc_card, rc_qr_area, rc_addr, rc_head, rc_meter,
    rc_status, rc_footer;
static int g_hot = -1, g_pressed = -1, g_focus = -1, g_focus_visible, g_open = -1, g_ignore_click = -1;
static int g_tracking;
static RECT g_paint; /* the area being repainted */

static ds_device g_devs[MAX_DEVICES];
static int g_dev_count;
static ds_netif g_nets[MAX_NETS];
static int g_net_count, g_net_sel;
static WCHAR g_addr[96];
static ds_qr g_qr;
static int g_qr_ok;

/* Shared with the capture thread, under g_cs. */
static CRITICAL_SECTION g_cs;
static ds_server *g_server;
static int g_fmt_rate;
static char g_fmt_name[256];
static char g_cap_err[512];
static int g_cap_err_set;
static volatile LONG g_audio_seen;

/* UI only */
static char g_server_err[256];
static int g_clients, g_prev_clients, g_auto_minimized;
static double g_meter;
static WCHAR g_status[600];
static int g_status_error;
static DWORD g_copied_at;
static int g_net_ticks;

static int S_(int px) { return util_scale(px, g_dpi); }

/* ------------------------------------------------------------------------ */
/* Theme                                                                    */
/* ------------------------------------------------------------------------ */

static int system_prefers_dark(void)
{
    DWORD v = 1, size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS)
        return v == 0;
    return 0;
}

/* Windows build number, read without the compatibility shims of GetVersionEx. */
static DWORD windows_build(void)
{
    typedef LONG(WINAPI * rtl_get_version_t)(OSVERSIONINFOW *);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    rtl_get_version_t get = nt ? (rtl_get_version_t)(void *)GetProcAddress(nt, "RtlGetVersion") : NULL;
    OSVERSIONINFOW v;
    memset(&v, 0, sizeof v);
    v.dwOSVersionInfoSize = sizeof v;
    if (!get || get(&v) != 0) return 0;
    return v.dwBuildNumber;
}

/* Popup menus follow the theme through uxtheme's unnamed SetPreferredAppMode
 * (ordinal 135) and FlushMenuThemes (136). Before Windows 10 1903 ordinal
 * 135 meant something else, so older systems keep light menus. */
static void set_menu_theme(int dark)
{
    if (windows_build() < 18362) return;
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) ux = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    typedef int(WINAPI * set_mode_t)(int);
    typedef void(WINAPI * flush_t)(void);
    set_mode_t set_mode = (set_mode_t)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    flush_t flush = (flush_t)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (set_mode) set_mode(dark ? 2 : 3); /* force dark / force light */
    if (flush) flush();
}

static void apply_theme(void)
{
    if (g_dark) {
        P.bg = RGB(0x11, 0x13, 0x18);
        P.surface = RGB(0x1B, 0x1F, 0x26);
        P.surface_hover = RGB(0x23, 0x28, 0x31);
        P.surface_press = RGB(0x2B, 0x31, 0x3B);
        P.border = RGB(0x2B, 0x31, 0x3B);
        P.text = RGB(0xE6, 0xED, 0xF3);
        P.muted = RGB(0x8B, 0x95, 0xA5);
        P.accent = RGB(0x5B, 0x9B, 0xFF);
        P.error = RGB(0xF8, 0x71, 0x71);
        P.primary = RGB(0x33, 0x78, 0xF5);
        P.primary_hover = RGB(0x4A, 0x88, 0xF7);
        P.primary_press = RGB(0x2A, 0x66, 0xD9);
    } else {
        P.bg = RGB(0xFF, 0xFF, 0xFF);
        P.surface = RGB(0xF1, 0xF5, 0xF9);
        P.surface_hover = RGB(0xE8, 0xEE, 0xF4);
        P.surface_press = RGB(0xE2, 0xE8, 0xF0);
        P.border = RGB(0xE2, 0xE8, 0xF0);
        P.text = RGB(0x0F, 0x17, 0x2A);
        P.muted = RGB(0x64, 0x74, 0x8B);
        P.accent = RGB(0x25, 0x63, 0xEB);
        P.error = RGB(0xDC, 0x26, 0x26);
        P.primary = RGB(0x25, 0x63, 0xEB);
        P.primary_hover = RGB(0x1D, 0x4E, 0xD8);
        P.primary_press = RGB(0x1E, 0x40, 0xAF);
    }
    P.on_primary = RGB(0xFF, 0xFF, 0xFF);
    if (g_hwnd) {
        BOOL dark = g_dark;
        DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        COLORREF caption = P.bg, caption_text = P.text;
        DwmSetWindowAttribute(g_hwnd, DWMWA_CAPTION_COLOR_, &caption, sizeof caption); /* Windows 11 */
        DwmSetWindowAttribute(g_hwnd, DWMWA_TEXT_COLOR_, &caption_text, sizeof caption_text);
        InvalidateRect(g_hwnd, NULL, FALSE);
    }
    set_menu_theme(g_dark);
}

/* ------------------------------------------------------------------------ */
/* Fonts, logo and layout (all depend on the DPI)                           */
/* ------------------------------------------------------------------------ */

static HFONT make_font(const WCHAR *face, int px, int weight)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -S_(px);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    return CreateFontIndirectW(&lf);
}

static void free_fonts(void)
{
    HFONT *all[] = {&f_title, &f_ver, &f_label, &f_body, &f_btn, &f_mono, &f_mono_small, &f_head, &f_small};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (*all[i]) DeleteObject(*all[i]);
        *all[i] = NULL;
    }
}

static void make_fonts(void)
{
    free_fonts();
    f_title = make_font(L"Segoe UI", 18, FW_SEMIBOLD);
    f_ver = make_font(L"Segoe UI", 12, FW_NORMAL);
    f_label = make_font(L"Segoe UI", 12, FW_SEMIBOLD);
    f_body = make_font(L"Segoe UI", 14, FW_NORMAL);
    f_btn = make_font(L"Segoe UI", 14, FW_SEMIBOLD);
    f_mono = make_font(L"Consolas", 15, FW_NORMAL);
    f_mono_small = make_font(L"Consolas", 13, FW_NORMAL); /* long addresses in the narrow card */
    f_head = make_font(L"Segoe UI", 15, FW_SEMIBOLD);
    f_small = make_font(L"Segoe UI", 12, FW_NORMAL);
}

/* The logo, rendered by core/icon.c at the exact pixel size for this DPI. */
static void make_logo(void)
{
    int size = S_(28);
    if (g_logo && g_logo_size == size) return;
    if (g_logo) DeleteObject(g_logo);
    g_logo = NULL;
    g_logo_size = size;
    unsigned char *rgba = (unsigned char *)malloc((size_t)size * size * 4);
    if (!rgba) return;
    ds_icon_render(size, 0, rgba);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    g_logo = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (g_logo && bits) {
        DWORD *px = (DWORD *)bits;
        for (int i = 0; i < size * size; i++) {
            unsigned r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
            /* AlphaBlend wants premultiplied BGRA */
            px[i] = (a << 24) | ((r * a + 127) / 255 << 16) | ((g * a + 127) / 255 << 8) | ((b * a + 127) / 255);
        }
    }
    free(rgba);
}

static void set_rect(RECT *r, int x, int y, int w, int h)
{
    r->left = S_(x);
    r->top = S_(y);
    r->right = S_(x + w);
    r->bottom = S_(y + h);
}

static void layout(void)
{
    const int m = 20, gap = 20;
    const int top = 60, bottom = WIN_H - m; /* the two columns */

    /* header row across the full width, 52 px tall */
    set_rect(&rc_logo, m, 12, 28, 28);
    set_rect(&rc_title, m + 38, 10, 240, 32);
    set_rect(&g_rc[C_MENU], WIN_W - m - 36 + 4, 8, 36, 36);

    /* left column: the join card, the copy button anchored to its bottom
     * and the QR code centred in the space above the address */
    const int cw = 212, pad = 16, qr = 168;
    set_rect(&rc_card, m, top, cw, bottom - top);
    int btn_y = bottom - pad - 40, addr_y = btn_y - 12 - 24;
    set_rect(&g_rc[C_COPY], m + pad, btn_y, cw - 2 * pad, 40);
    set_rect(&rc_addr, m + 4, addr_y, cw - 8, 24);
    set_rect(&rc_qr_area, m + (cw - qr) / 2, top + (addr_y - top - qr) / 2, qr, qr);

    /* right column: selectors, test tone, status, footer hint */
    const int x = m + cw + gap, w = WIN_W - m - x;
    set_rect(&rc_lbl_source, x, top, w, 16);
    set_rect(&g_rc[C_SOURCE], x, top + 18, w, 40);
    set_rect(&rc_lbl_net, x, top + 72, w, 16);
    set_rect(&g_rc[C_NETWORK], x, top + 90, w, 40);
    set_rect(&g_rc[C_TONE], x, top + 144, 140, 40);

    set_rect(&rc_head, x, top + 200, w, 24);
    set_rect(&g_rc[C_RETRY], x + w - 76, top + 198, 76, 28);
    set_rect(&rc_meter, x, top + 232, w, 6);
    set_rect(&rc_status, x, top + 244, w, 32);
    set_rect(&rc_footer, x, bottom - 32, w, 32); /* the text sits on its bottom edge */
}

static void window_size_for_dpi(int dpi, int *w, int *h)
{
    RECT r = {0, 0, util_scale(WIN_W, dpi), util_scale(WIN_H, dpi)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0, (UINT)dpi);
    *w = r.right - r.left;
    *h = r.bottom - r.top;
}

static void set_window_icons(void)
{
    HICON big = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXICON, (UINT)g_dpi),
                                  GetSystemMetricsForDpi(SM_CYICON, (UINT)g_dpi), 0);
    HICON little = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetricsForDpi(SM_CXSMICON, (UINT)g_dpi),
                                    GetSystemMetricsForDpi(SM_CYSMICON, (UINT)g_dpi), 0);
    HICON old;
    if (big && (old = (HICON)SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)big)) != NULL) DestroyIcon(old);
    if (little && (old = (HICON)SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)little)) != NULL) DestroyIcon(old);
}

static void dpi_changed(void)
{
    make_fonts();
    make_logo();
    layout();
    set_window_icons();
}

/* ------------------------------------------------------------------------ */
/* Drawing primitives                                                       */
/* ------------------------------------------------------------------------ */

typedef float (*sdf_fn)(float x, float y, const void *ctx);
typedef struct rrect_t { float cx, cy, hw, hh, r; } rrect_t;
typedef struct seg_t { float ax, ay, bx, by, r; } seg_t;
typedef struct icon_t { int kind; float cx, cy, s; } icon_t;
enum { ICON_MENU, ICON_CHEVRON };

static float sd_rrect(float x, float y, const rrect_t *b)
{
    float qx = fabsf(x - b->cx) - (b->hw - b->r);
    float qy = fabsf(y - b->cy) - (b->hh - b->r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    if (inside > 0) inside = 0;
    return sqrtf(ox * ox + oy * oy) + inside - b->r;
}

static float sd_seg(float x, float y, const seg_t *s)
{
    float px = x - s->ax, py = y - s->ay, dx = s->bx - s->ax, dy = s->by - s->ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float ex = px - dx * t, ey = py - dy * t;
    return sqrtf(ex * ex + ey * ey) - s->r;
}

static float sdf_rrect(float x, float y, const void *c) { return sd_rrect(x, y, (const rrect_t *)c); }

static float sdf_icon(float x, float y, const void *c)
{
    const icon_t *ic = (const icon_t *)c;
    float s = ic->s, cx = ic->cx, cy = ic->cy, d = 1e9f;
    if (ic->kind == ICON_MENU) {
        for (int i = -1; i <= 1; i++) {
            seg_t line = {cx - s * 0.42f, cy + (float)i * s * 0.3f, cx + s * 0.42f, cy + (float)i * s * 0.3f, s * 0.06f};
            float e = sd_seg(x, y, &line);
            if (e < d) d = e;
        }
        return d;
    }
    /* ICON_CHEVRON: pointing down */
    seg_t a = {cx - s * 0.32f, cy - s * 0.15f, cx, cy + s * 0.17f, s * 0.07f};
    seg_t b = {cx, cy + s * 0.17f, cx + s * 0.32f, cy - s * 0.15f, s * 0.07f};
    float da = sd_seg(x, y, &a), db = sd_seg(x, y, &b);
    return da < db ? da : db;
}

static int visible(const RECT *r)
{
    RECT t;
    return IntersectRect(&t, r, &g_paint);
}

/* Fills the coverage of a signed distance shape (evaluated at absolute
 * pixel centres) inside box with col, anti-aliased over one pixel. */
static void aa_draw(HDC dc, const RECT *box, sdf_fn f, const void *ctx, COLORREF col)
{
    int w = box->right - box->left, h = box->bottom - box->top;
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        return;
    }
    HDC mdc = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mdc, bmp);
    DWORD *px = (DWORD *)bits;
    unsigned r = GetRValue(col), g = GetGValue(col), b = GetBValue(col);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float d = f((float)(box->left + x) + 0.5f, (float)(box->top + y) + 0.5f, ctx);
            float cov = 0.5f - d;
            if (cov < 0) cov = 0;
            if (cov > 1) cov = 1;
            unsigned a = (unsigned)(cov * 255.0f + 0.5f);
            px[y * w + x] = (a << 24) | ((r * a / 255) << 16) | ((g * a / 255) << 8) | (b * a / 255);
        }
    }
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    AlphaBlend(dc, box->left, box->top, w, h, mdc, 0, 0, w, h, bf);
    SelectObject(mdc, old);
    DeleteDC(mdc);
    DeleteObject(bmp);
}

static void fill_rect(HDC dc, const RECT *r, COLORREF col)
{
    HBRUSH b = CreateSolidBrush(col);
    FillRect(dc, r, b);
    DeleteObject(b);
}

/* A rounded rectangle: the straight parts as plain fills, only the four
 * corners through the distance function. */
static void fill_round(HDC dc, const RECT *r, int radius, COLORREF col)
{
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    rrect_t s = {(float)(r->left + r->right) / 2, (float)(r->top + r->bottom) / 2, (float)w / 2, (float)h / 2,
                 (float)radius};
    RECT mid = {r->left + radius, r->top, r->right - radius, r->bottom};
    RECT side = {r->left, r->top + radius, r->right, r->bottom - radius};
    fill_rect(dc, &mid, col);
    fill_rect(dc, &side, col);
    RECT c[4] = {{r->left, r->top, r->left + radius, r->top + radius},
                 {r->right - radius, r->top, r->right, r->top + radius},
                 {r->left, r->bottom - radius, r->left + radius, r->bottom},
                 {r->right - radius, r->bottom - radius, r->right, r->bottom}};
    for (int i = 0; i < 4; i++) aa_draw(dc, &c[i], sdf_rrect, &s, col);
}

/* Rounded rectangle with a border of border_px. */
static void box_round(HDC dc, const RECT *r, int radius, COLORREF fill, COLORREF border)
{
    int bw = S_(1) > 0 ? S_(1) : 1;
    fill_round(dc, r, radius, border);
    RECT in = {r->left + bw, r->top + bw, r->right - bw, r->bottom - bw};
    fill_round(dc, &in, radius - bw, fill);
}

static void draw_icon(HDC dc, const RECT *r, int kind, float size, COLORREF col)
{
    icon_t ic = {kind, (float)(r->left + r->right) / 2, (float)(r->top + r->bottom) / 2, size};
    aa_draw(dc, r, sdf_icon, &ic, col);
}

static void draw_text(HDC dc, const WCHAR *t, const RECT *r, HFONT font, COLORREF col, UINT flags)
{
    RECT rr = *r;
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, t, -1, &rr, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

static int text_width(HDC dc, const WCHAR *t, HFONT font)
{
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

static int has_focus_ring(int c)
{
    return g_focus == c && g_focus_visible && GetFocus() == g_hwnd;
}

static void draw_focus_ring(HDC dc, const RECT *r, int radius, COLORREF behind)
{
    RECT o = *r, i = *r;
    InflateRect(&o, S_(3), S_(3));
    InflateRect(&i, S_(1), S_(1));
    fill_round(dc, &o, radius + S_(3), P.accent);
    fill_round(dc, &i, radius + S_(1), behind);
}

/* ------------------------------------------------------------------------ */
/* Texts shown in the window                                                */
/* ------------------------------------------------------------------------ */

static const ds_device *find_device(const char *id)
{
    for (int i = 0; i < g_dev_count; i++)
        if (strcmp(g_devs[i].id, id) == 0) return &g_devs[i];
    return NULL;
}

static void source_label(WCHAR *out, size_t cap)
{
    if (!S.device[0]) {
        swprintf(out, cap, L"Default output");
        return;
    }
    const ds_device *d = find_device(S.device);
    util_utf8_to_wbuf(d ? d->name : S.device_name[0] ? S.device_name : "Sound output", out, cap);
}

static void network_label(int i, WCHAR *out, size_t cap)
{
    WCHAR name[128], ip[48];
    if (i < 0 || i >= g_net_count) {
        swprintf(out, cap, L"No network");
        return;
    }
    util_utf8_to_wbuf(g_nets[i].name, name, 128);
    util_utf8_to_wbuf(g_nets[i].ip, ip, 48);
    swprintf(out, cap, L"%s  \x00B7  %s", name, ip);
}

/* ------------------------------------------------------------------------ */
/* Painting                                                                 */
/* ------------------------------------------------------------------------ */

static void paint_selector(HDC dc, int c, const WCHAR *text)
{
    const RECT *r = &g_rc[c];
    if (!visible(r)) return;
    COLORREF fill = g_open == c || g_pressed == c ? P.surface_press : g_hot == c ? P.surface_hover : P.surface;
    if (has_focus_ring(c)) draw_focus_ring(dc, r, S_(8), P.bg);
    box_round(dc, r, S_(8), fill, P.border);
    RECT t = {r->left + S_(12), r->top, r->right - S_(36), r->bottom};
    draw_text(dc, text, &t, f_body, P.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    RECT ch = {r->right - S_(32), r->top + (r->bottom - r->top - S_(20)) / 2, r->right - S_(12),
               r->top + (r->bottom - r->top - S_(20)) / 2 + S_(20)};
    draw_icon(dc, &ch, ICON_CHEVRON, (float)S_(14), P.muted);
}

static void paint_button(HDC dc, int c, const WCHAR *text, int primary, COLORREF behind)
{
    const RECT *r = &g_rc[c];
    if (!visible(r)) return;
    int down = g_pressed == c && g_hot == c;
    if (has_focus_ring(c)) draw_focus_ring(dc, r, S_(8), behind);
    COLORREF fg;
    if (primary) {
        COLORREF fill = down ? P.primary_press : g_hot == c ? P.primary_hover : P.primary;
        fill_round(dc, r, S_(8), fill);
        fg = P.on_primary;
    } else {
        /* on a surface coloured card the resting fill is the window colour, so the button still stands out */
        COLORREF rest = behind == P.surface ? P.bg : P.surface;
        COLORREF fill = down ? P.surface_press : g_hot == c ? P.surface_hover : rest;
        box_round(dc, r, S_(8), fill, P.border);
        fg = P.text;
    }
    draw_text(dc, text, r, f_btn, fg, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
}

static void paint_header(HDC dc)
{
    if (g_logo && visible(&rc_logo)) {
        HDC mdc = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mdc, g_logo);
        BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        AlphaBlend(dc, rc_logo.left, rc_logo.top, g_logo_size, g_logo_size, mdc, 0, 0, g_logo_size, g_logo_size, bf);
        SelectObject(mdc, old);
        DeleteDC(mdc);
    }
    if (visible(&rc_title)) {
        draw_text(dc, L"Dospeka", &rc_title, f_title, P.text, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        int tw = text_width(dc, L"Dospeka", f_title);
        RECT v = {rc_title.left + tw + S_(8), rc_title.top + S_(3), rc_title.right, rc_title.bottom};
        draw_text(dc, VERSION_W, &v, f_ver, P.muted, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }
    const RECT *m = &g_rc[C_MENU];
    if (visible(m)) {
        if (has_focus_ring(C_MENU)) draw_focus_ring(dc, m, S_(8), P.bg);
        if (g_open == C_MENU || g_pressed == C_MENU) fill_round(dc, m, S_(8), P.surface_press);
        else if (g_hot == C_MENU) fill_round(dc, m, S_(8), P.surface_hover);
        else fill_round(dc, m, S_(8), P.bg);
        draw_icon(dc, m, ICON_MENU, (float)S_(18), P.text);
    }
}

static void paint_qr(HDC dc)
{
    if (!g_qr_ok || !visible(&rc_qr_area)) return;
    int total = g_qr.size + 8; /* four modules of quiet zone on each side */
    int area = rc_qr_area.right - rc_qr_area.left;
    int mod = area / total;
    if (mod < 1) mod = 1;
    int tile = total * mod;
    int x0 = rc_qr_area.left + (area - tile) / 2, y0 = rc_qr_area.top + (area - tile) / 2;
    RECT t = {x0, y0, x0 + tile, y0 + tile};
    fill_round(dc, &t, S_(8), RGB(255, 255, 255));
    HBRUSH dark = CreateSolidBrush(RGB(0x0F, 0x17, 0x2A));
    for (int y = 0; y < g_qr.size; y++) {
        int x = 0;
        while (x < g_qr.size) {
            if (!ds_qr_dark(&g_qr, x, y)) {
                x++;
                continue;
            }
            int run = x;
            while (run < g_qr.size && ds_qr_dark(&g_qr, run, y)) run++;
            RECT m = {x0 + (x + 4) * mod, y0 + (y + 4) * mod, x0 + (run + 4) * mod, y0 + (y + 5) * mod};
            FillRect(dc, &m, dark);
            x = run;
        }
    }
    DeleteObject(dark);
}

static void paint_status(HDC dc)
{
    int server_ok = g_server != NULL; /* only the UI thread changes it */
    if (visible(&rc_head)) {
        WCHAR head[64];
        COLORREF col = P.accent;
        RECT hr = rc_head;
        if (!server_ok) {
            swprintf(head, 64, L"Not streaming");
            col = P.error;
            hr.right = g_rc[C_RETRY].left - S_(8);
        } else if (g_clients == 0) {
            swprintf(head, 64, L"No devices listening");
        } else if (g_clients == 1) {
            swprintf(head, 64, L"1 device listening");
        } else {
            swprintf(head, 64, L"%d devices listening", g_clients);
        }
        draw_text(dc, head, &hr, f_head, col, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    if (!server_ok) {
        paint_button(dc, C_RETRY, L"Retry", 0, P.bg);
        RECT er = {rc_meter.left, rc_meter.top - S_(2), rc_status.right, rc_status.bottom};
        if (visible(&er)) {
            WCHAR msg[256];
            util_utf8_to_wbuf(g_server_err[0] ? g_server_err : "The server could not start.", msg, 256);
            draw_text(dc, msg, &er, f_small, P.error, DT_WORDBREAK | DT_LEFT | DT_END_ELLIPSIS | DT_EDITCONTROL);
        }
        return;
    }
    if (visible(&rc_meter)) {
        int h = rc_meter.bottom - rc_meter.top;
        fill_round(dc, &rc_meter, h / 2, P.border);
        int w = (int)((double)(rc_meter.right - rc_meter.left) * g_meter + 0.5);
        if (w >= h) {
            RECT f = {rc_meter.left, rc_meter.top, rc_meter.left + w, rc_meter.bottom};
            fill_round(dc, &f, h / 2, P.accent);
        } else if (w > 0) {
            /* too short for round ends: a dot that grows in */
            RECT f = {rc_meter.left, rc_meter.top, rc_meter.left + h, rc_meter.bottom};
            fill_round(dc, &f, h / 2, P.accent);
        }
    }
    if (visible(&rc_status))
        draw_text(dc, g_status, &rc_status, f_small, g_status_error ? P.error : P.muted,
                  DT_WORDBREAK | DT_LEFT | DT_END_ELLIPSIS | DT_EDITCONTROL);
}

static void paint(HDC dc, const RECT *client)
{
    fill_rect(dc, &g_paint, P.bg);
    paint_header(dc);

    if (visible(&rc_lbl_source)) draw_text(dc, L"Sound source", &rc_lbl_source, f_label, P.muted, DT_SINGLELINE | DT_VCENTER);
    WCHAR text[300];
    source_label(text, 300);
    paint_selector(dc, C_SOURCE, text);
    if (visible(&rc_lbl_net)) draw_text(dc, L"Network", &rc_lbl_net, f_label, P.muted, DT_SINGLELINE | DT_VCENTER);
    network_label(g_net_sel, text, 300);
    paint_selector(dc, C_NETWORK, text);

    if (visible(&rc_card)) {
        /* the card is drawn whole when any part of it changes */
        box_round(dc, &rc_card, S_(12), P.surface, P.border);
        paint_qr(dc);
        HFONT mono = text_width(dc, g_addr, f_mono) <= rc_addr.right - rc_addr.left ? f_mono : f_mono_small;
        draw_text(dc, g_addr, &rc_addr, mono, P.text, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
        int copied = g_copied_at && GetTickCount() - g_copied_at < COPIED_MS;
        paint_button(dc, C_COPY, copied ? L"Copied" : L"Copy address", 0, P.surface);
    }
    paint_button(dc, C_TONE, L"Test tone", 1, P.bg);

    paint_status(dc);
    if (visible(&rc_footer)) {
        /* one line when it fits, else two; either way resting on the bottom edge */
        const WCHAR *hint = L"Open the address on a device on the same network, or scan the code.";
        const UINT flags = DT_WORDBREAK | DT_LEFT | DT_EDITCONTROL;
        RECT fr = rc_footer;
        HGDIOBJ old = SelectObject(dc, f_small);
        DrawTextW(dc, hint, -1, &fr, flags | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, old);
        int h = fr.bottom - fr.top;
        if (h > rc_footer.bottom - rc_footer.top) h = rc_footer.bottom - rc_footer.top;
        fr = rc_footer;
        fr.top = fr.bottom - h;
        draw_text(dc, hint, &fr, f_small, P.muted, flags);
    }
    (void)client;
}

static void on_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    int w = client.right, h = client.bottom;
    if (w > 0 && h > 0) {
        HDC mdc = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
        HGDIOBJ old = SelectObject(mdc, bmp);
        g_paint = ps.rcPaint;
        IntersectClipRect(mdc, g_paint.left, g_paint.top, g_paint.right, g_paint.bottom);
        paint(mdc, &client);
        BitBlt(dc, g_paint.left, g_paint.top, g_paint.right - g_paint.left, g_paint.bottom - g_paint.top, mdc,
               g_paint.left, g_paint.top, SRCCOPY);
        SelectObject(mdc, old);
        DeleteObject(bmp);
        DeleteDC(mdc);
    }
    EndPaint(hwnd, &ps);
}

static void invalidate(const RECT *r)
{
    if (g_hwnd) InvalidateRect(g_hwnd, r, FALSE);
}

static void invalidate_control(int c)
{
    if (c < 0 || c >= C_COUNT) return;
    RECT r = g_rc[c];
    InflateRect(&r, S_(4), S_(4)); /* the focus ring */
    invalidate(&r);
}

/* ------------------------------------------------------------------------ */
/* Capture and server wiring                                                */
/* ------------------------------------------------------------------------ */

static void ev_format(void *user, int rate, int channels, const char *name)
{
    (void)user;
    (void)channels;
    EnterCriticalSection(&g_cs);
    g_fmt_rate = rate;
    snprintf(g_fmt_name, sizeof g_fmt_name, "%s", name ? name : "");
    if (g_server) ds_server_set_source(g_server, rate, g_fmt_name);
    LeaveCriticalSection(&g_cs);
}

static void ev_audio(void *user, const float *frames, size_t count, int channels)
{
    (void)user;
    EnterCriticalSection(&g_cs);
    if (g_server) ds_server_push(g_server, frames, count, channels);
    LeaveCriticalSection(&g_cs);
    if (count) InterlockedExchange(&g_audio_seen, 1);
}

static void ev_error(void *user, const char *message)
{
    (void)user;
    EnterCriticalSection(&g_cs);
    g_cap_err_set = message != NULL;
    snprintf(g_cap_err, sizeof g_cap_err, "%s", message ? message : "");
    LeaveCriticalSection(&g_cs);
}

static void start_capture(void)
{
    ds_capture_events ev = {NULL, ev_format, ev_audio, ev_error};
    char err[256] = "";
    ds_capture_stop();
    EnterCriticalSection(&g_cs);
    g_fmt_rate = 0;
    g_fmt_name[0] = 0;
    g_cap_err_set = 0;
    g_cap_err[0] = 0;
    LeaveCriticalSection(&g_cs);
    InterlockedExchange(&g_audio_seen, 0);
    if (!ds_capture_start(S.device, &ev, err, sizeof err)) ev_error(NULL, err[0] ? err : "Could not start sound capture.");
}

static void start_server(void)
{
    char host[256];
    ds_host_name(host, sizeof host);
    g_server_err[0] = 0;
    ds_server *s = ds_server_start(g_port, host, g_server_err, sizeof g_server_err);
    if (!s && !g_server_err[0]) snprintf(g_server_err, sizeof g_server_err, "Port %d could not be opened.", g_port);
    EnterCriticalSection(&g_cs);
    g_server = s;
    if (s && g_fmt_rate) ds_server_set_source(s, g_fmt_rate, g_fmt_name);
    LeaveCriticalSection(&g_cs);
    invalidate(NULL);
}

static void stop_server(void)
{
    EnterCriticalSection(&g_cs);
    ds_server *s = g_server;
    g_server = NULL;
    LeaveCriticalSection(&g_cs);
    if (s) ds_server_stop(s);
}

/* ------------------------------------------------------------------------ */
/* Network adapters and the join address                                    */
/* ------------------------------------------------------------------------ */

static void update_address(void)
{
    WCHAR addr[96];
    char utf8[96];
    const char *ip = g_net_sel >= 0 && g_net_sel < g_net_count ? g_nets[g_net_sel].ip : "127.0.0.1";
    swprintf(addr, 96, L"http://%hs:%d", ip, g_port);
    if (wcscmp(addr, g_addr) == 0 && g_qr_ok) return;
    wcscpy(g_addr, addr);
    util_wide_to_buf(addr, utf8, sizeof utf8);
    g_qr_ok = ds_qr_encode((const unsigned char *)utf8, strlen(utf8), &g_qr);
    invalidate(&rc_card);
}

static int pick_network(void)
{
    if (!S.iface_ip[0] && !S.iface_name[0]) return 0;
    for (int i = 0; i < g_net_count; i++)
        if (strcmp(g_nets[i].ip, S.iface_ip) == 0 && strcmp(g_nets[i].name, S.iface_name) == 0) return i;
    for (int i = 0; i < g_net_count; i++) /* the address changed (DHCP) */
        if (S.iface_name[0] && strcmp(g_nets[i].name, S.iface_name) == 0) return i;
    for (int i = 0; i < g_net_count; i++) /* the adapter was renamed */
        if (S.iface_ip[0] && strcmp(g_nets[i].ip, S.iface_ip) == 0) return i;
    return 0; /* the default route; the choice is kept for when it returns */
}

static void scan_networks(int force)
{
    ds_netif list[MAX_NETS];
    int n = ds_netif_list(list, MAX_NETS);
    if (n < 0) n = 0;
    if (!force && n == g_net_count && memcmp(list, g_nets, (size_t)n * sizeof list[0]) == 0) return;
    memcpy(g_nets, list, (size_t)n * sizeof list[0]);
    g_net_count = n;
    g_net_sel = n ? pick_network() : -1;
    update_address();
    invalidate(&g_rc[C_NETWORK]);
}

/* ------------------------------------------------------------------------ */
/* Status (the 60 ms timer)                                                 */
/* ------------------------------------------------------------------------ */

static void format_rate(int rate, WCHAR *out, size_t cap)
{
    if (rate % 1000 == 0) swprintf(out, cap, L"%d kHz", rate / 1000);
    else swprintf(out, cap, L"%.1f kHz", (double)rate / 1000.0);
}

static void build_status(const ds_server_info *info, WCHAR *out, size_t cap, int *is_error)
{
    char name[256], err[512];
    int rate, err_set;
    EnterCriticalSection(&g_cs);
    snprintf(name, sizeof name, "%s", g_fmt_name);
    snprintf(err, sizeof err, "%s", g_cap_err);
    err_set = g_cap_err_set;
    rate = g_fmt_rate;
    LeaveCriticalSection(&g_cs);
    *is_error = 0;
    if (err_set) {
        util_utf8_to_wbuf(err, out, cap);
        *is_error = 1;
        return;
    }
    WCHAR src[256], r[32];
    if (name[0]) util_utf8_to_wbuf(name, src, 256);
    else source_label(src, 256);
    if (info && info->sample_rate > 0) rate = info->sample_rate;
    const WCHAR *state = L"waiting for sound";
    if (info && info->tone_playing) state = L"test tone";
    else if (info && info->has_signal) state = L"streaming";
    else if (g_audio_seen) state = L"quiet";
    if (rate > 0) {
        format_rate(rate, r, 32);
        swprintf(out, cap, L"%s  \x00B7  %s  \x00B7  %s", src, r, state);
    } else {
        swprintf(out, cap, L"%s  \x00B7  %s", src, state);
    }
}

static void clients_changed(int now, int before)
{
    if (before == 0 && now > 0 && S.minimize_on_connect && !IsIconic(g_hwnd)) {
        ShowWindow(g_hwnd, SW_MINIMIZE);
        g_auto_minimized = 1;
    } else if (before > 0 && now == 0 && g_auto_minimized) {
        g_auto_minimized = 0;
        if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    }
}

static void on_tick(void)
{
    ds_server_info info;
    memset(&info, 0, sizeof info);
    info.level_db = -100;
    if (g_server) ds_server_get_info(g_server, &info);

    g_clients = info.clients;
    if (g_clients != g_prev_clients) {
        clients_changed(g_clients, g_prev_clients);
        g_prev_clients = g_clients;
        invalidate(&rc_head);
    }
    if (!IsIconic(g_hwnd) && g_auto_minimized && g_clients > 0) g_auto_minimized = 0; /* the user brought it back */

    /* the meter: fast attack, slow release */
    double target = g_server ? ds_meter_pos(info.level_db) : 0;
    double old = g_meter;
    g_meter += (target - g_meter) * (target > g_meter ? 0.6 : 0.12);
    if (g_meter < 0.002) g_meter = 0;
    int px_old = (int)(old * (rc_meter.right - rc_meter.left)), px_new = (int)(g_meter * (rc_meter.right - rc_meter.left));
    if (px_old != px_new) invalidate(&rc_meter);

    WCHAR status[600];
    int is_error = 0;
    build_status(g_server ? &info : NULL, status, 600, &is_error);
    if (wcscmp(status, g_status) != 0 || is_error != g_status_error) {
        wcscpy(g_status, status);
        g_status_error = is_error;
        invalidate(&rc_status);
        invalidate(&g_rc[C_SOURCE]);
    }
    if (g_copied_at && GetTickCount() - g_copied_at >= COPIED_MS) {
        g_copied_at = 0;
        invalidate(&g_rc[C_COPY]);
    }
    if (++g_net_ticks >= NET_SCAN_TICKS) {
        g_net_ticks = 0;
        scan_networks(0);
    }
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static void copy_address(void)
{
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(g_addr) + 1) * sizeof(WCHAR);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void *p = GlobalLock(mem);
        if (p) {
            memcpy(p, g_addr, bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    g_copied_at = GetTickCount();
    if (!g_copied_at) g_copied_at = 1;
    invalidate(&g_rc[C_COPY]);
}

/* Opens a popup list under control c and returns the chosen command (0 for none). */
static int popup_under(int c, HMENU m, int right_align)
{
    RECT r = g_rc[c];
    POINT pt = {right_align ? r.right : r.left, r.bottom + S_(4)};
    ClientToScreen(g_hwnd, &pt);
    RECT ex = r;
    MapWindowPoints(g_hwnd, NULL, (POINT *)&ex, 2);
    TPMPARAMS tp;
    tp.cbSize = sizeof tp;
    tp.rcExclude = ex;
    g_open = c;
    invalidate_control(c);
    UpdateWindow(g_hwnd);
    int cmd = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_VERTICAL | (right_align ? TPM_RIGHTALIGN : TPM_LEFTALIGN),
                                    pt.x, pt.y, g_hwnd, &tp);
    g_open = -1;
    invalidate_control(c);
    /* The click that closed the list on this very control must not open it again. */
    POINT cur;
    GetCursorPos(&cur);
    ScreenToClient(g_hwnd, &cur);
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) && PtInRect(&r, cur)) g_ignore_click = c;
    return cmd;
}

static void choose_source(void)
{
    g_dev_count = ds_capture_list(g_devs, MAX_DEVICES);
    HMENU m = CreatePopupMenu();
    int present = !S.device[0];
    for (int i = 0; i < g_dev_count; i++) {
        WCHAR name[300];
        util_utf8_to_wbuf(g_devs[i].name, name, 300);
        UINT flags = MF_STRING | (strcmp(g_devs[i].id, S.device) == 0 ? MF_CHECKED : 0);
        if (strcmp(g_devs[i].id, S.device) == 0) present = 1;
        AppendMenuW(m, flags, (UINT_PTR)(IDM_LIST_FIRST + i), name);
        if (i == 0 && g_dev_count > 1) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }
    if (!present) {
        /* the chosen device is away: show it, so the user sees what is selected */
        WCHAR name[300], label[340];
        util_utf8_to_wbuf(S.device_name[0] ? S.device_name : "Chosen output", name, 300);
        swprintf(label, 340, L"%s (not connected)", name);
        AppendMenuW(m, MF_STRING | MF_CHECKED | MF_GRAYED, 0, label);
    }
    int cmd = popup_under(C_SOURCE, m, 0);
    DestroyMenu(m);
    int i = cmd - IDM_LIST_FIRST;
    if (cmd < IDM_LIST_FIRST || i >= g_dev_count) return;
    if (strcmp(g_devs[i].id, S.device) == 0) return;
    snprintf(S.device, sizeof S.device, "%s", g_devs[i].id);
    snprintf(S.device_name, sizeof S.device_name, "%s", i == 0 ? "" : g_devs[i].name);
    settings_save(&S);
    start_capture();
    invalidate(NULL);
}

static void choose_network(void)
{
    scan_networks(0);
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < g_net_count; i++) {
        WCHAR label[300];
        network_label(i, label, 300);
        AppendMenuW(m, MF_STRING | (i == g_net_sel ? MF_CHECKED : 0), (UINT_PTR)(IDM_LIST_FIRST + i), label);
    }
    if (!g_net_count) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No network");
    int cmd = popup_under(C_NETWORK, m, 0);
    DestroyMenu(m);
    int i = cmd - IDM_LIST_FIRST;
    if (cmd < IDM_LIST_FIRST || i >= g_net_count) return;
    g_net_sel = i;
    snprintf(S.iface_ip, sizeof S.iface_ip, "%s", g_nets[i].ip);
    snprintf(S.iface_name, sizeof S.iface_name, "%s", g_nets[i].name);
    settings_save(&S);
    update_address();
    invalidate(&g_rc[C_NETWORK]);
}

static HRESULT CALLBACK about_cb(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LONG_PTR data)
{
    (void)wp;
    (void)data;
    if (msg == TDN_HYPERLINK_CLICKED) ShellExecuteW(hwnd, L"open", (const WCHAR *)lp, NULL, NULL, SW_SHOWNORMAL);
    return S_OK;
}

static void show_about(void)
{
    TASKDIALOGCONFIG tc;
    memset(&tc, 0, sizeof tc);
    tc.cbSize = sizeof tc;
    tc.hwndParent = g_hwnd;
    tc.hInstance = g_inst;
    tc.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.pszWindowTitle = L"About Dospeka";
    tc.pszMainIcon = MAKEINTRESOURCEW(IDI_APP);
    tc.pszMainInstruction = L"Dospeka " VERSION_W;
    tc.pszContent = L"Plays your PC's sound on any device with a browser.\n\n"
                    L"Copyright (C) 2026 Dogukan Sahil and Dospeka contributors\n"
                    L"Free software under the GNU General Public License, version 3 (GPL-3.0-only).\n\n"
                    L"<a href=\"" URL_W L"\">" URL_W L"</a>";
    tc.dwCommonButtons = TDCBF_OK_BUTTON;
    tc.pfCallback = about_cb;
    TaskDialogIndirect(&tc, NULL, NULL, NULL);
}

static void do_install(void)
{
    if (!inst_interactive_install(g_hwnd)) return;
    /* Hand over: this copy closes (freeing the port and the single
     * instance mutex) and the installed one starts. */
    WCHAR exe[DS_PATH_MAX];
    inst_installed_exe(exe, DS_PATH_MAX);
    autostart_refresh(exe);
    g_launch_installed = 1;
    DestroyWindow(g_hwnd);
}

static void do_uninstall(void)
{
    int running_installed = inst_running_installed();
    if (!inst_interactive_uninstall(g_hwnd)) return;
    /* The uninstaller closes the installed copy itself; a portable copy
     * keeps running. */
    if (running_installed && IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
}

static void show_menu(void)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), IDM_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING | (S.minimize_on_connect ? MF_CHECKED : 0), IDM_MINIMIZE, L"Minimize when a device connects");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    if (inst_is_installed()) AppendMenuW(m, MF_STRING, IDM_UNINSTALL, L"Uninstall Dospeka");
    else AppendMenuW(m, MF_STRING, IDM_INSTALL, L"Install Dospeka on This PC");
    AppendMenuW(m, MF_STRING, IDM_WEBSITE, L"Open project page");
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"About Dospeka");
    int cmd = popup_under(C_MENU, m, 1);
    DestroyMenu(m);
    switch (cmd) {
    case IDM_AUTOSTART:
        if (autostart_enabled()) {
            autostart_remove();
        } else {
            WCHAR exe[DS_PATH_MAX];
            inst_preferred_exe(exe, DS_PATH_MAX);
            autostart_set(exe);
        }
        break;
    case IDM_MINIMIZE:
        S.minimize_on_connect = !S.minimize_on_connect;
        settings_save(&S);
        break;
    case IDM_INSTALL: do_install(); break;
    case IDM_UNINSTALL: do_uninstall(); break;
    case IDM_WEBSITE: ShellExecuteW(g_hwnd, L"open", URL_W, NULL, NULL, SW_SHOWNORMAL); break;
    case IDM_ABOUT: show_about(); break;
    default: break;
    }
}

static void activate(int c)
{
    switch (c) {
    case C_MENU: show_menu(); break;
    case C_SOURCE: choose_source(); break;
    case C_NETWORK: choose_network(); break;
    case C_COPY: copy_address(); break;
    case C_TONE:
        if (g_server) ds_server_test_tone(g_server);
        break;
    case C_RETRY:
        if (!g_server) start_server();
        if (g_focus == C_RETRY && g_server) g_focus = C_TONE;
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------------ */
/* Input                                                                    */
/* ------------------------------------------------------------------------ */

static int control_enabled(int c)
{
    if (c == C_RETRY) return g_server == NULL;
    return 1;
}

static int hit_test(int x, int y)
{
    POINT pt = {x, y};
    for (int c = 0; c < C_COUNT; c++)
        if (control_enabled(c) && PtInRect(&g_rc[c], pt)) return c;
    return -1;
}

static void set_hot(int c)
{
    if (c == g_hot) return;
    invalidate_control(g_hot);
    g_hot = c;
    invalidate_control(g_hot);
}

static void move_focus(int dir)
{
    int c = g_focus;
    for (int i = 0; i < C_COUNT; i++) {
        c = c < 0 ? (dir > 0 ? 0 : C_COUNT - 1) : (c + dir + C_COUNT) % C_COUNT;
        if (control_enabled(c)) break;
    }
    invalidate_control(g_focus);
    g_focus = c;
    g_focus_visible = 1;
    invalidate_control(g_focus);
}

static int is_menu_control(int c)
{
    return c == C_MENU || c == C_SOURCE || c == C_NETWORK;
}

static void on_key(WPARAM vk, LPARAM lp)
{
    int repeat = (lp & (1 << 30)) != 0;
    if (vk == VK_TAB) {
        move_focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
    } else if ((vk == VK_RETURN || vk == VK_SPACE) && !repeat) {
        if (g_focus >= 0 && control_enabled(g_focus)) activate(g_focus);
    } else if (vk == 'C' && GetKeyState(VK_CONTROL) < 0 && !repeat) {
        copy_address();
    } else if ((vk == VK_DOWN || vk == VK_F4) && (g_focus == C_SOURCE || g_focus == C_NETWORK) && !repeat) {
        activate(g_focus);
    }
}

/* ------------------------------------------------------------------------ */
/* Window procedure                                                         */
/* ------------------------------------------------------------------------ */

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_dpi = (int)GetDpiForWindow(hwnd);
        apply_theme();
        dpi_changed();
        SetTimer(hwnd, TIMER_TICK, TICK_MS, NULL);
        return 0;
    case WM_PAINT: on_paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wp == TIMER_TICK) on_tick();
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        dpi_changed();
        const RECT *s = (const RECT *)lp;
        int w, h;
        window_size_for_dpi(g_dpi, &w, &h);
        SetWindowPos(hwnd, NULL, s->left, s->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        invalidate(NULL);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp((const WCHAR *)lp, L"ImmersiveColorSet") == 0) {
            int dark = system_prefers_dark();
            if (dark != g_dark) {
                g_dark = dark;
                apply_theme();
            }
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&t);
            g_tracking = 1;
        }
        set_hot(hit_test((short)LOWORD(lp), (short)HIWORD(lp)));
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = 0;
        set_hot(-1);
        return 0;
    case WM_LBUTTONDOWN: {
        int c = hit_test((short)LOWORD(lp), (short)HIWORD(lp));
        if (g_focus_visible) {
            g_focus_visible = 0;
            invalidate_control(g_focus);
        }
        if (c < 0) return 0;
        if (g_ignore_click == c) {
            g_ignore_click = -1;
            return 0;
        }
        g_ignore_click = -1;
        g_focus = c;
        if (is_menu_control(c)) {
            activate(c);
            return 0;
        }
        g_pressed = c;
        SetCapture(hwnd);
        invalidate_control(c);
        return 0;
    }
    case WM_LBUTTONUP: {
        int c = g_pressed;
        g_ignore_click = -1;
        if (c < 0) return 0;
        g_pressed = -1;
        ReleaseCapture();
        invalidate_control(c);
        if (hit_test((short)LOWORD(lp), (short)HIWORD(lp)) == c) activate(c);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_pressed >= 0) {
            invalidate_control(g_pressed);
            g_pressed = -1;
        }
        return 0;
    case WM_KEYDOWN: on_key(wp, lp); return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: invalidate_control(g_focus); return 0;
    case WM_APP_SHOW:
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        else ShowWindow(hwnd, SW_SHOW);
        g_auto_minimized = 0;
        SetForegroundWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_TICK);
        ds_capture_stop();
        stop_server();
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------------ */
/* Start-up                                                                 */
/* ------------------------------------------------------------------------ */

static int has_flag(int argc, WCHAR **argv, const WCHAR *flag)
{
    for (int i = 1; i < argc; i++)
        if (CompareStringOrdinal(argv[i], -1, flag, -1, TRUE) == CSTR_EQUAL) return 1;
    return 0;
}

static int parse_port(int argc, WCHAR **argv)
{
    for (int i = 1; i + 1 < argc; i++) {
        if (CompareStringOrdinal(argv[i], -1, L"--port", -1, TRUE) != CSTR_EQUAL) continue;
        WCHAR *end = NULL;
        long p = wcstol(argv[i + 1], &end, 10);
        if (end && *end == 0 && p >= 1024 && p <= 65535) return (int)p;
        MessageBoxW(NULL, L"--port needs a number from 1024 to 65535. Using the default port.", L"Dospeka",
                    MB_ICONWARNING | MB_OK);
    }
    return DOSPEKA_DEFAULT_PORT;
}

/* A second start brings the running window forward and ends. */
static void forward_to_running(int minimized)
{
    HWND w = FindWindowW(WINDOW_CLASS, NULL);
    if (!w || minimized) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    AllowSetForegroundWindow(pid);
    PostMessageW(w, WM_APP_SHOW, 0, 0);
    SetForegroundWindow(w);
}

static void handover_args(WCHAR *out, size_t cap)
{
    if (g_port != DOSPEKA_DEFAULT_PORT) swprintf(out, cap, L"--port %d", g_port);
    else out[0] = 0;
}

static void center_on_monitor(HWND hwnd)
{
    RECT wr;
    GetWindowRect(hwnd, &wr);
    MONITORINFO mi = {sizeof mi};
    POINT pt;
    GetCursorPos(&pt);
    if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2;
    int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev;
    (void)cmdline;
    g_inst = inst;
    SetCurrentProcessExplicitAppUserModelID(DS_APP_ID);

    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int exit_code = 0;
    if (argv && inst_handle_command_line(argc, argv, &exit_code)) {
        LocalFree(argv);
        return exit_code;
    }
    int portable = argv && has_flag(argc, argv, L"--portable");
    int minimized = argv && has_flag(argc, argv, L"--minimized");
    g_port = argv ? parse_port(argc, argv) : DOSPEKA_DEFAULT_PORT;
    if (argv) LocalFree(argv);

    HANDLE mutex = CreateMutexW(NULL, FALSE, INSTANCE_MUTEX);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        forward_to_running(minimized);
        CloseHandle(mutex);
        return 0;
    }

    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    InitializeCriticalSection(&g_cs);

    settings_load(&S);
    WCHAR exe[DS_PATH_MAX];
    inst_preferred_exe(exe, DS_PATH_MAX);
    if (!S.migrated) {
        autostart_migrate(exe);
        S.migrated = 1;
        settings_save(&S);
    }
    autostart_refresh(exe);

    if (!portable && !minimized && inst_startup_offer(&S)) {
        WCHAR args[32];
        handover_args(args, 32);
        if (mutex) CloseHandle(mutex);
        inst_launch_installed(args);
        if (SUCCEEDED(com)) CoUninitialize();
        return 0;
    }

    g_dark = system_prefers_dark();
    g_dev_count = ds_capture_list(g_devs, MAX_DEVICES);
    {
        const ds_device *d = S.device[0] ? find_device(S.device) : NULL;
        if (d && strcmp(d->name, S.device_name) != 0) {
            snprintf(S.device_name, sizeof S.device_name, "%s", d->name);
            settings_save(&S);
        }
    }

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&wc);

    int w, h;
    window_size_for_dpi((int)GetDpiForSystem(), &w, &h);
    HWND hwnd = CreateWindowExW(0, WINDOW_CLASS, L"Dospeka", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                CW_USEDEFAULT, CW_USEDEFAULT, w, h, NULL, NULL, inst, NULL);
    if (!hwnd) return 1;
    window_size_for_dpi(g_dpi, &w, &h); /* the window may sit on a monitor with another DPI */
    SetWindowPos(hwnd, NULL, 0, 0, w, h, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    center_on_monitor(hwnd);

    scan_networks(1);
    start_server();
    start_capture();
    on_tick();

    ShowWindow(hwnd, minimized ? SW_SHOWMINNOACTIVE : show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    free_fonts();
    if (g_logo) DeleteObject(g_logo);
    if (mutex) CloseHandle(mutex);
    if (g_launch_installed) {
        WCHAR args[32];
        handover_args(args, 32);
        inst_launch_installed(args);
    }
    DeleteCriticalSection(&g_cs);
    if (SUCCEEDED(com)) CoUninitialize();
    return (int)msg.wParam;
}
