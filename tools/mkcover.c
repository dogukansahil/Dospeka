/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * mkcover: draws the 1280 x 640 repository cover (README banner and GitHub
 * social preview) and writes it as PNG. Everything in the picture is drawn
 * here from geometry: the logo comes from core/icon.c, the QR code from
 * core/qr.c, the window and phone mock-ups are simple shapes, and the text
 * is set with fonts that ship with Windows. The PNG encoder is the one built
 * into Windows (GDI+), so no third-party code or artwork is involved.
 *
 * Windows only. Build and run with "build.bat cover", which writes
 * docs/images/cover.png.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/icon.h"
#include "core/qr.h"

#define W 1280
#define H 640
#define PI 3.14159265358979

static DWORD *g_px; /* 0x00RRGGBB, top-down */
static HDC g_dc;

/* ---- pixels ------------------------------------------------------------- */

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void blend(int x, int y, COLORREF c, double a)
{
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    if (a > 1) a = 1;
    DWORD *p = &g_px[y * W + x];
    double r0 = (double)((*p >> 16) & 255), g0 = (double)((*p >> 8) & 255), b0 = (double)(*p & 255);
    double r = r0 + ((double)GetRValue(c) - r0) * a;
    double g = g0 + ((double)GetGValue(c) - g0) * a;
    double b = b0 + ((double)GetBValue(c) - b0) * a;
    *p = ((DWORD)(r + 0.5) << 16) | ((DWORD)(g + 0.5) << 8) | (DWORD)(b + 0.5);
}

/* ---- shapes as signed distance functions ------------------------------- */

enum { SH_RRECT, SH_CIRCLE, SH_SEG };

typedef struct shape {
    int kind;
    double cx, cy, hw, hh, r; /* rounded rectangle / circle */
    double x1, y1, x2, y2;    /* segment (r = half thickness) */
} shape;

static double sd_shape(const shape *s, double x, double y)
{
    if (s->kind == SH_RRECT) return ds_sd_round_rect(x, y, s->cx, s->cy, s->hw, s->hh, s->r);
    if (s->kind == SH_CIRCLE) return sqrt((x - s->cx) * (x - s->cx) + (y - s->cy) * (y - s->cy)) - s->r;
    double dx = s->x2 - s->x1, dy = s->y2 - s->y1, px = x - s->x1, py = y - s->y1;
    double len2 = dx * dx + dy * dy, t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double ex = px - dx * t, ey = py - dy * t;
    return sqrt(ex * ex + ey * ey) - s->r;
}

/* Fills a shape; feather > 1 gives a soft edge (used for shadows). */
static void fill(const shape *s, COLORREF c, double alpha, double feather)
{
    double ext = (s->kind == SH_SEG ? s->r : 0) + feather + 2;
    double x0, y0, x1, y1;
    if (s->kind == SH_SEG) {
        x0 = fmin(s->x1, s->x2) - ext;
        x1 = fmax(s->x1, s->x2) + ext;
        y0 = fmin(s->y1, s->y2) - ext;
        y1 = fmax(s->y1, s->y2) + ext;
    } else {
        double hw = s->kind == SH_CIRCLE ? s->r : s->hw, hh = s->kind == SH_CIRCLE ? s->r : s->hh;
        x0 = s->cx - hw - ext;
        x1 = s->cx + hw + ext;
        y0 = s->cy - hh - ext;
        y1 = s->cy + hh + ext;
    }
    for (int y = (int)y0; y <= (int)y1; y++)
        for (int x = (int)x0; x <= (int)x1; x++) {
            double d = sd_shape(s, x + 0.5, y + 0.5);
            blend(x, y, c, alpha * clamp01(0.5 - d / feather));
        }
}

static void rrect(double x, double y, double w, double h, double r, COLORREF c, double a)
{
    shape s = {SH_RRECT, x + w / 2, y + h / 2, w / 2, h / 2, r, 0, 0, 0, 0};
    fill(&s, c, a, 1);
}

static void circle(double cx, double cy, double r, COLORREF c, double a)
{
    shape s = {SH_CIRCLE, cx, cy, 0, 0, r, 0, 0, 0, 0};
    fill(&s, c, a, 1);
}

static void line(double x1, double y1, double x2, double y2, double width, COLORREF c, double a)
{
    shape s = {SH_SEG, 0, 0, 0, 0, width / 2, x1, y1, x2, y2};
    fill(&s, c, a, 1);
}

static COLORREF mix(COLORREF a, COLORREF b, double t)
{
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t + 0.5),
               (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t + 0.5),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t + 0.5));
}

static COLORREF brand(double t)
{
    return RGB((int)((ds_icon_top[0] + (ds_icon_bottom[0] - ds_icon_top[0]) * t) * 255 + 0.5),
               (int)((ds_icon_top[1] + (ds_icon_bottom[1] - ds_icon_top[1]) * t) * 255 + 0.5),
               (int)((ds_icon_top[2] + (ds_icon_bottom[2] - ds_icon_top[2]) * t) * 255 + 0.5));
}

/* A disc with the brand gradient from top to bottom. */
static void brand_disc(double cx, double cy, double r)
{
    for (int y = (int)(cy - r - 2); y <= (int)(cy + r + 2); y++)
        for (int x = (int)(cx - r - 2); x <= (int)(cx + r + 2); x++) {
            double d = sqrt((x + 0.5 - cx) * (x + 0.5 - cx) + (y + 0.5 - cy) * (y + 0.5 - cy)) - r;
            blend(x, y, brand(clamp01((y + 0.5 - (cy - r)) / (2 * r))), clamp01(0.5 - d));
        }
}

/* A rounded rectangle with the brand gradient from top to bottom. */
static void brand_rrect(double x, double y, double w, double h, double r)
{
    for (int py = (int)y - 2; py <= (int)(y + h) + 2; py++)
        for (int px = (int)x - 2; px <= (int)(x + w) + 2; px++) {
            double d = ds_sd_round_rect(px + 0.5, py + 0.5, x + w / 2, y + h / 2, w / 2, h / 2, r);
            blend(px, py, brand(clamp01((py + 0.5 - y) / h)), clamp01(0.5 - d));
        }
}

/* An arc of a ring around (cx, cy), centred on direction dir (radians),
 * spanning +-half; the ends are soft so the waves read as sound. */
static void arc(double cx, double cy, double r, double dir, double half, double width, COLORREF c, double a)
{
    double ext = r + width + 2;
    for (int y = (int)(cy - ext); y <= (int)(cy + ext); y++)
        for (int x = (int)(cx - ext); x <= (int)(cx + ext); x++) {
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            double d = fabs(sqrt(dx * dx + dy * dy) - r) - width / 2;
            double ang = atan2(dy, dx) - dir;
            while (ang > PI) ang -= 2 * PI;
            while (ang < -PI) ang += 2 * PI;
            double f = clamp01((half - fabs(ang)) / (half * 0.35));
            blend(x, y, c, a * clamp01(0.5 - d) * f);
        }
}

/* ---- text (GDI on the same pixels) -------------------------------------- */

static HFONT make_font(const WCHAR *face, int px, int weight)
{
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
}

static void text(int x, int y, const WCHAR *t, const WCHAR *face, int px, int weight, COLORREF c)
{
    GdiFlush();
    HFONT f = make_font(face, px, weight);
    HGDIOBJ old = SelectObject(g_dc, f);
    SetBkMode(g_dc, TRANSPARENT);
    SetTextColor(g_dc, c);
    TextOutW(g_dc, x, y, t, (int)wcslen(t));
    SelectObject(g_dc, old);
    DeleteObject(f);
    GdiFlush();
}

static int text_width(const WCHAR *t, const WCHAR *face, int px, int weight)
{
    HFONT f = make_font(face, px, weight);
    HGDIOBJ old = SelectObject(g_dc, f);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(g_dc, t, (int)wcslen(t), &sz);
    SelectObject(g_dc, old);
    DeleteObject(f);
    return sz.cx;
}

static void text_center(int cx, int y, const WCHAR *t, const WCHAR *face, int px, int weight, COLORREF c)
{
    text(cx - text_width(t, face, px, weight) / 2, y, t, face, px, weight, c);
}

/* Largest size up to px that fits maxw. */
static int fit(const WCHAR *t, const WCHAR *face, int px, int weight, int maxw)
{
    while (px > 8 && text_width(t, face, px, weight) > maxw) px--;
    return px;
}

/* A rounded label with an outline. */
static int pill(int x, int y, const WCHAR *t, int fs)
{
    int w = text_width(t, L"Segoe UI", fs, FW_SEMIBOLD) + 30;
    rrect(x, y, w, 42, 21, RGB(120, 160, 255), 0.16);
    rrect(x + 1, y + 1, w - 2, 40, 20, RGB(16, 26, 48), 0.85);
    text(x + 16, (int)(y + 21 - fs * 0.68), t, L"Segoe UI", fs, FW_SEMIBOLD, RGB(214, 226, 248));
    return x + w + 12;
}

/* ---- the logo ----------------------------------------------------------- */

static void logo(int x0, int y0, int size)
{
    static unsigned char rgba[128 * 128 * 4];
    for (int py = -6; py < size + 24; py++)
        for (int px = -6; px < size + 6; px++) {
            /* soft glow below the tile */
            double gy = (py - size * 0.62) / (size * 0.55), gx = (px - size * 0.5) / (size * 0.62);
            double glow = 1 - sqrt(gx * gx + gy * gy);
            if (glow > 0) blend(x0 + px, y0 + py + 10, RGB(47, 111, 235), glow * glow * 0.35);
        }
    ds_icon_render(size, 0, rgba);
    for (int py = 0; py < size; py++)
        for (int px = 0; px < size; px++) {
            const unsigned char *p = &rgba[(py * size + px) * 4];
            blend(x0 + px, y0 + py, RGB(p[0], p[1], p[2]), p[3] / 255.0);
        }
}

/* Small logo at any size, for the mock-ups. */
static void mini_logo(double x, double y, double size)
{
    const int ss = 4;
    int n = (int)(size + 0.5);
    for (int py = 0; py < n; py++)
        for (int px = 0; px < n; px++) {
            double bg = 0, fg = 0;
            for (int sy = 0; sy < ss; sy++)
                for (int sx = 0; sx < ss; sx++) {
                    double u = (px + (sx + 0.5) / ss) / n, v = (py + (sy + 0.5) / ss) / n;
                    if (ds_sd_round_rect(u, v, 0.5, 0.5, 0.5, 0.5, ds_icon_radius) <= 0) {
                        bg += 1;
                        fg += ds_icon_mark(u, v);
                    }
                }
            bg /= ss * ss;
            fg /= ss * ss;
            double k = bg > 0 ? fg / bg : 0;
            COLORREF c = mix(brand((double)py / n), RGB(255, 255, 255), k);
            blend((int)x + px, (int)y + py, c, bg);
        }
}

/* ---- the window mock-up (dark theme, 680 x 408 logical px with the title bar) -------- */

static const COLORREF C_BG = RGB(17, 19, 24), C_SURF = RGB(27, 31, 38), C_BORDER = RGB(43, 49, 59);
static const COLORREF C_TEXT = RGB(230, 237, 243), C_MUTED = RGB(139, 149, 165), C_ACCENT = RGB(91, 155, 255);

static void qr_tile(double x, double y, int mod, const ds_qr *q)
{
    int n = q->size + 8, side = n * mod;
    rrect(x, y, side, side, 8, RGB(255, 255, 255), 1);
    for (int my = 0; my < q->size; my++)
        for (int mx = 0; mx < q->size; mx++) {
            if (!ds_qr_dark(q, mx, my)) continue;
            for (int py = 0; py < mod; py++)
                for (int px = 0; px < mod; px++)
                    blend((int)x + (mx + 4) * mod + px, (int)y + (my + 4) * mod + py, RGB(15, 23, 42), 1);
        }
}

static void window_mock(int x, int y, double s)
{
    const WCHAR *ui = L"Segoe UI";
#define SX(v) (x + (v) * s)
#define SY(v) (y + (v) * s)
#define SS(v) ((v) * s)
#define FS(v) ((int)((v) * s + 1.3))
    double w = 682 * s, h = 408 * s;
    shape shadow = {SH_RRECT, x + w / 2.0, y + h / 2.0 + 24, w / 2.0, h / 2.0, 12, 0, 0, 0, 0};
    fill(&shadow, RGB(0, 0, 0), 0.6, 48);
    rrect(x - 1, y - 1, w + 2, h + 2, 11, C_BORDER, 1);
    rrect(x, y, w, h, 10, C_BG, 1);

    /* title bar */
    rrect(x, y, w, SS(32), 10, RGB(22, 24, 29), 1);
    rrect(x, y + SS(20), w, SS(12), 0, RGB(22, 24, 29), 1);
    mini_logo(SX(9), SY(8), SS(16));
    text((int)SX(31), (int)SY(7), L"Dospeka", ui, FS(13), FW_NORMAL, C_TEXT);
    line(SX(560), SY(16), SX(570), SY(16), 1.2, C_MUTED, 1);
    rrect(SX(608), SY(11), SS(10), SS(10), 1, C_BORDER, 0.9);
    rrect(SX(609), SY(12), SS(8), SS(8), 1, RGB(22, 24, 29), 1);
    line(SX(654), SY(11), SX(664), SY(21), 1.2, C_MUTED, 1);
    line(SX(664), SY(11), SX(654), SY(21), 1.2, C_MUTED, 1);

    /* header */
    mini_logo(SX(21), SY(43), SS(30));
    text((int)SX(59), (int)SY(45), L"Dospeka", ui, FS(18), FW_SEMIBOLD, C_TEXT);
    text((int)SX(59) + text_width(L"Dospeka", ui, FS(18), FW_SEMIBOLD) + 6, (int)SY(52), L"2.0.0", ui, FS(12), FW_NORMAL,
         C_MUTED);
    for (int i = -1; i <= 1; i++) line(SX(639), SY(57 + i * 6), SX(655), SY(57 + i * 6), 2, C_TEXT, 1);

    /* join card (left) with a real QR code */
    rrect(SX(21), SY(91), SS(214), SS(296), SS(12), C_BORDER, 1);
    rrect(SX(22), SY(92), SS(212), SS(294), SS(11), C_SURF, 1);
    ds_qr q;
    static const char addr[] = "http://192.168.1.20:8765";
    memset(&q, 0, sizeof q);
    if (ds_qr_encode((const unsigned char *)addr, sizeof addr - 1, &q)) {
        int mod = 4, side = (q.size + 8) * mod;
        qr_tile((int)(SX(128) - side / 2.0), (int)SY(108), mod, &q);
    }
    text_center((int)SX(128), (int)SY(299), L"http://192.168.1.20:8765", L"Consolas", FS(13), FW_NORMAL, C_TEXT);
    rrect(SX(36), SY(331), SS(184), SS(40), SS(8), C_BORDER, 1);
    rrect(SX(37), SY(332), SS(182), SS(38), SS(7), C_BG, 1);
    text_center((int)SX(128), (int)SY(341), L"Copy address", ui, FS(14), FW_SEMIBOLD, C_TEXT);

    /* right column */
    text((int)SX(253), (int)SY(90), L"Sound source", ui, FS(12), FW_SEMIBOLD, C_MUTED);
    rrect(SX(253), SY(108), SS(407), SS(42), SS(9), C_BORDER, 1);
    rrect(SX(254), SY(109), SS(405), SS(40), SS(8), C_SURF, 1);
    text((int)SX(266), (int)SY(119), L"Default output", ui, FS(14), FW_NORMAL, C_TEXT);
    text((int)SX(253), (int)SY(162), L"Network", ui, FS(12), FW_SEMIBOLD, C_MUTED);
    rrect(SX(253), SY(180), SS(407), SS(42), SS(9), C_BORDER, 1);
    rrect(SX(254), SY(181), SS(405), SS(40), SS(8), C_SURF, 1);
    text((int)SX(266), (int)SY(191), L"Wi-Fi  \x00B7  192.168.1.20", ui, FS(14), FW_NORMAL, C_TEXT);
    for (int k = 0; k < 2; k++) {
        double cy = k ? 201 : 129;
        line(SX(633), SY(cy - 2), SX(638), SY(cy + 3), 1.6, C_MUTED, 1);
        line(SX(638), SY(cy + 3), SX(643), SY(cy - 2), 1.6, C_MUTED, 1);
    }
    brand_rrect(SX(253), SY(235), SS(140), SS(40), SS(9));
    text_center((int)SX(323), (int)SY(244), L"Test tone", ui, FS(14), FW_SEMIBOLD, RGB(255, 255, 255));

    /* status */
    text((int)SX(253), (int)SY(293), L"2 devices listening", ui, FS(17), FW_SEMIBOLD, C_ACCENT);
    rrect(SX(253), SY(322), SS(407), SS(6), SS(3), RGB(52, 58, 70), 1);
    rrect(SX(253), SY(322), SS(250), SS(6), SS(3), C_ACCENT, 1);
    text((int)SX(253), (int)SY(335), L"Default output  \x00B7  48 kHz  \x00B7  streaming", ui, FS(12), FW_NORMAL, C_MUTED);
    text((int)SX(253), (int)SY(372), L"Open the address on a device on the same network, or scan the code.", ui, FS(11),
         FW_NORMAL, C_MUTED);
#undef SX
#undef SY
#undef SS
#undef FS
}

/* ---- the phone mock-up showing the web page ------------------------------ */

static void phone_mock(int x, int y, int w, int h)
{
    const WCHAR *ui = L"Segoe UI";
    double cx = x + w / 2.0;
    shape shadow = {SH_RRECT, x + w / 2.0, y + h / 2.0 + 22, w / 2.0, h / 2.0, 30, 0, 0, 0, 0};
    fill(&shadow, RGB(0, 0, 0), 0.65, 44);
    rrect(x, y, w, h, 34, RGB(70, 78, 94), 1);       /* frame */
    rrect(x + 2, y + 2, w - 4, h - 4, 32, RGB(10, 11, 14), 1);
    rrect(x + 9, y + 9, w - 18, h - 18, 26, C_BG, 1); /* screen */
    rrect(cx - 28, y + 17, 56, 12, 6, RGB(10, 11, 14), 1); /* camera pill */

    /* header: logo and name */
    int tw = text_width(L"Dospeka", ui, 19, FW_BOLD);
    double gx = cx - (28 + 10 + tw) / 2.0;
    mini_logo(gx, y + 40, 28);
    text((int)(gx + 38), y + 40, L"Dospeka", ui, 19, FW_BOLD, C_TEXT);

    /* the play/stop button with its glow */
    double by = y + 104, r = 34;
    shape glow = {SH_CIRCLE, cx, by + 6, 0, 0, r, 0, 0, 0, 0};
    fill(&glow, RGB(47, 111, 235), 0.45, 30);
    brand_disc(cx, by, r);
    rrect(cx - 10, by - 10, 20, 20, 5, RGB(255, 255, 255), 1); /* stop square: it is playing */
    text_center((int)cx, (int)(by + r + 8), L"Playing", ui, 20, FW_SEMIBOLD, C_TEXT);
    text_center((int)cx, (int)(by + r + 38), L"DESKTOP  \x00B7  Speakers  \x00B7  48 kHz", ui, 11, FW_NORMAL, C_MUTED);

    /* volume slider */
    double vy = y + h - 84;
    rrect(x + 26, vy, w - 52, 44, 14, C_BORDER, 1);
    rrect(x + 27, vy + 1, w - 54, 42, 13, C_SURF, 1);
    /* speaker glyph */
    rrect(x + 43, vy + 18, 5, 8, 1, C_MUTED, 1);
    line(x + 48, vy + 18, x + 55, vy + 13, 2, C_MUTED, 1);
    line(x + 48, vy + 26, x + 55, vy + 31, 2, C_MUTED, 1);
    line(x + 55, vy + 13, x + 55, vy + 31, 2, C_MUTED, 1);
    double sx0 = x + 68, sx1 = x + w - 44, sk = sx0 + (sx1 - sx0) * 0.72;
    line(sx0, vy + 22, sx1, vy + 22, 4, RGB(52, 58, 70), 1);
    line(sx0, vy + 22, sk, vy + 22, 4, C_ACCENT, 1);
    circle(sk, vy + 22, 7, C_ACCENT, 1);
    rrect(cx - 40, y + h - 22, 80, 4, 2, RGB(70, 78, 94), 1); /* home bar */
}

/* ---- PNG through GDI+ (part of Windows) ---------------------------------- */

typedef struct {
    UINT32 version;
    void *debug_callback;
    BOOL suppress_thread;
    BOOL suppress_codecs;
} gdiplus_startup_input;

int WINAPI GdiplusStartup(ULONG_PTR *token, const gdiplus_startup_input *input, void *output);
void WINAPI GdiplusShutdown(ULONG_PTR token);
int WINAPI GdipCreateBitmapFromScan0(INT w, INT h, INT stride, INT format, BYTE *scan0, void **bitmap);
int WINAPI GdipSaveImageToFile(void *image, const WCHAR *file, const CLSID *encoder, const void *params);
int WINAPI GdipDisposeImage(void *image);

static int save_png(const WCHAR *path)
{
    static const CLSID png = {0x557CF406, 0x1A04, 0x11D3, {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
    gdiplus_startup_input in = {1, NULL, FALSE, FALSE};
    ULONG_PTR token;
    if (GdiplusStartup(&token, &in, NULL) != 0) return 0;
    void *bmp = NULL;
    int ok = GdipCreateBitmapFromScan0(W, H, W * 4, 0x00022009 /* 32bpp RGB */, (BYTE *)g_px, &bmp) == 0 &&
             GdipSaveImageToFile(bmp, path, &png, NULL) == 0;
    if (bmp) GdipDisposeImage(bmp);
    GdiplusShutdown(token);
    return ok;
}

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2) {
        fwprintf(stderr, L"usage: mkcover <output.png>\n");
        return 2;
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_dc = CreateCompatibleDC(NULL);
    HBITMAP dib = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, (void **)&g_px, NULL, 0);
    if (!dib || !g_px) return 1;
    SelectObject(g_dc, dib);

    /* background: deep navy, lighter towards the bottom right, a blue glow
     * behind the mock-ups and a faint dot grid */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            double t = (x / (double)W) * 0.55 + (y / (double)H) * 0.45;
            double r = 10 + 14 * t, g = 16 + 22 * t, b = 32 + 42 * t;
            double gx = (x - 980) / 600.0, gy = (y - 300) / 420.0;
            double glow = 1 - sqrt(gx * gx + gy * gy);
            if (glow > 0) {
                glow = glow * glow * 0.45;
                r += (47 - r) * glow;
                g += (111 - g) * glow;
                b += (235 - b) * glow;
            }
            g_px[y * W + x] = ((DWORD)r << 16) | ((DWORD)g << 8) | (DWORD)b;
        }
    for (int y = 20; y < H; y += 32)
        for (int x = 20; x < W; x += 32) circle(x, y, 1.3, RGB(255, 255, 255), 0.05);

    /* right side: the window, sound waves flowing to the phone, the phone */
    window_mock(702, 34, 0.82);
    for (int i = 0; i < 3; i++)
        arc(985, 480, 30 + i * 26, 0.0, 0.7, 6, RGB(120, 170, 255), 0.95 - i * 0.25);
    phone_mock(1070, 358, 186, 300);

    /* left column */
    logo(88, 96, 112);
    text(224, 90, L"Dospeka", L"Segoe UI", 104, FW_SEMIBOLD, RGB(245, 248, 252));
    const WCHAR *head = L"Your PC's sound, on every screen";
    text(90, 250, head, L"Segoe UI", fit(head, L"Segoe UI", 40, FW_SEMIBOLD, 570), FW_SEMIBOLD, RGB(230, 237, 246));
    text(90, 312, L"Phones, tablets and laptops become speakers.", L"Segoe UI", 24, FW_NORMAL, RGB(152, 170, 200));
    text(90, 344, L"Open an address or scan a code. Written in plain C.", L"Segoe UI", 24, FW_NORMAL,
         RGB(152, 170, 200));
    int px = 90;
    px = pill(px, 420, L"No app on the phone", 18);
    px = pill(px, 420, L"Lock-screen playback", 18);
    pill(px, 420, L"~450 KB, no runtime", 18);
    text(92, 522, L"Windows 10 and 11   \x00B7   Linux (Debian, GTK 3)   \x00B7   GPL-3.0", L"Segoe UI", 19, FW_NORMAL,
         RGB(120, 138, 168));

    int ok = save_png(argv[1]);
    DeleteObject(dib);
    DeleteDC(g_dc);
    if (!ok) {
        fwprintf(stderr, L"mkcover: could not write %ls\n", argv[1]);
        return 1;
    }
    return 0;
}
