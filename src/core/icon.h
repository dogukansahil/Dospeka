/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Dospeka logo as geometry: a rounded square with a blue gradient and
 * a white speaker mark (concentric rings with sound waves on the left).
 * One source for the application icon (tools/mkicon.c), the cover image
 * (tools/mkcover.c), the window, and the picture the web page and the
 * phone's lock screen show (served by the engine as /icon.png).
 */
#ifndef DS_ICON_H
#define DS_ICON_H

/* Brand colours, 0..1 per channel: the gradient from top to bottom. */
extern const double ds_icon_top[3];
extern const double ds_icon_bottom[3];
extern const double ds_icon_radius; /* corner radius of the tile, unit square */

/* Coverage (0..1) of the white mark at unit coordinates (x, y), y grows
 * downwards. Pure geometry, no font, no image. */
double ds_icon_mark(double x, double y);

/* Signed distance to a rounded rectangle centred at (cx, cy) with half
 * sizes hw, hh and corner radius r; negative inside. */
double ds_sd_round_rect(double x, double y, double cx, double cy, double hw, double hh, double r);

/* Renders the icon at size x size pixels into rgba (rows top-down, 4 bytes
 * per pixel, straight alpha), antialiased by supersampling. margin is the
 * empty border as a fraction of the size (0 for none). */
void ds_icon_render(int size, double margin, unsigned char *rgba);

#endif
