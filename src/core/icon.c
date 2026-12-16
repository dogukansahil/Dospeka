/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Dospeka logo as geometry. A rounded square with a blue gradient and a
 * white mark: a speaker seen from the front (an outer ring, an inner ring and
 * a centre dot) with two sound-wave arcs on its left, concentric with the
 * rings and shorter the further out they are. Everything is a signed distance
 * or an analytic test, so the logo needs no font and no image.
 */
#include "icon.h"

#include <math.h>
#include <stddef.h>

const double ds_icon_top[3] = {0.20, 0.47, 0.96};
const double ds_icon_bottom[3] = {0.11, 0.30, 0.78};
const double ds_icon_radius = 0.22;

/* Centre of the speaker. Pushed right of the tile centre so that the waves
 * on the left balance the weight of the rings (optical centring). */
#define CX 0.600
#define CY 0.500

/* Stroke widths are chosen to stay at least about one pixel at 16 px. */
#define RING_OUT_R 0.265 /* centre line of the outer ring */
#define RING_OUT_W 0.080
#define RING_IN_R 0.150
#define RING_IN_W 0.070
#define DOT_R 0.047
#define WAVE_W 0.055
#define PI 3.14159265358979323846

double ds_sd_round_rect(double x, double y, double cx, double cy, double hw, double hh, double r)
{
    double qx = fabs(x - cx) - (hw - r);
    double qy = fabs(y - cy) - (hh - r);
    double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    double outside = sqrt(ox * ox + oy * oy);
    double inside = (qx > qy ? qx : qy);
    if (inside > 0) inside = 0;
    return outside + inside - r;
}

/* Distance from (x, y) to the centre line of an arc of radius r around the
 * speaker centre, pointing left, spanning +-half radians. The ends are round
 * (the distance to the end points), so a stroke of width w gets round caps. */
static double dist_to_wave(double x, double y, double r, double half)
{
    double dx = x - CX, dy = y - CY;
    double ang = atan2(dy, -dx); /* 0 pointing left, grows downwards */
    double len = sqrt(dx * dx + dy * dy);
    if (fabs(ang) <= half) return fabs(len - r);
    {
        double ea = ang > 0 ? half : -half;
        double ex = CX - r * cos(ea), ey = CY + r * sin(ea);
        double ux = x - ex, uy = y - ey;
        return sqrt(ux * ux + uy * uy);
    }
}

double ds_icon_mark(double x, double y)
{
    double dx = x - CX, dy = y - CY;
    double len = sqrt(dx * dx + dy * dy);
    if (fabs(len - RING_OUT_R) <= RING_OUT_W * 0.5) return 1.0;
    if (fabs(len - RING_IN_R) <= RING_IN_W * 0.5) return 1.0;
    if (len <= DOT_R) return 1.0;
    if (dx < 0) {
        if (dist_to_wave(x, y, 0.375, 42.0 * PI / 180.0) <= WAVE_W * 0.5) return 1.0;
        if (dist_to_wave(x, y, 0.470, 33.0 * PI / 180.0) <= WAVE_W * 0.5) return 1.0;
    }
    return 0.0;
}

void ds_icon_render(int size, double margin, unsigned char *rgba)
{
    const int ss = size <= 64 ? 8 : 4; /* supersampling per axis */
    int px, py, sx, sy;
    for (py = 0; py < size; py++) {
        double t = (double)py / (size - 1 > 0 ? size - 1 : 1);
        double base[3];
        int c;
        for (c = 0; c < 3; c++) base[c] = ds_icon_top[c] + (ds_icon_bottom[c] - ds_icon_top[c]) * t;
        for (px = 0; px < size; px++) {
            double bg = 0, fg = 0, k;
            unsigned char *p = rgba + ((size_t)py * size + px) * 4;
            for (sy = 0; sy < ss; sy++) {
                for (sx = 0; sx < ss; sx++) {
                    double x = (px + (sx + 0.5) / ss) / size;
                    double y = (py + (sy + 0.5) / ss) / size;
                    /* the tile is scaled by margin; the mark stays inside it */
                    if (ds_sd_round_rect(x, y, 0.5, 0.5, 0.5 - margin, 0.5 - margin, ds_icon_radius) <= 0) {
                        double u = 0.5 + (x - 0.5) / (1.0 - 2.0 * margin);
                        double v = 0.5 + (y - 0.5) / (1.0 - 2.0 * margin);
                        bg += 1;
                        fg += ds_icon_mark(u, v);
                    }
                }
            }
            bg /= ss * ss;
            fg /= ss * ss;
            k = bg > 0 ? fg / bg : 0; /* the mark lies inside the tile */
            for (c = 0; c < 3; c++) p[c] = (unsigned char)((base[c] * (1 - k) + k) * 255.0 + 0.5);
            p[3] = (unsigned char)(bg * 255.0 + 0.5);
        }
    }
}
