/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The Linux front end (GTK 3): one fixed-size landscape window with the join
 * card (QR code and address) on the left and the sound source, the network
 * and the listening status on the right.
 * It starts the streaming server, wires PulseAudio/PipeWire capture
 * (capture_pulse.c) to it, keeps the settings in ~/.config/dospeka/ and the
 * login entry in ~/.config/autostart/.
 */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <glib-unix.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "version.h"
#include "core/icon.h"
#include "core/pcm.h"
#include "core/qr.h"
#include "engine/capture.h"
#include "engine/netif.h"
#include "engine/os.h"
#include "engine/server.h"

#define APP_ID "io.github.dogukansahil.Dospeka"
#define MAX_DEVICES 64
#define MAX_NETIFS 32
#define WIN_W 680
#define WIN_H 376
#define PAD 20
#define GAP 20
#define LOGO_PX 28
#define CARD_W 212     /* the join card, border and padding included */
#define CARD_PAD 16
#define QR_PX 168      /* logical size of the code including its quiet zone */
#define QR_QUIET 4
#define ADDR_MAX_W (CARD_W - 2 * CARD_PAD - 2) /* room for the address inside the card */

/* ---- state ---------------------------------------------------------------- */

static GtkApplication *g_app;
static GtkWidget *g_win, *g_device_combo, *g_net_combo, *g_qr_area, *g_addr_label, *g_copy_btn, *g_tone_btn;
static GtkWidget *g_count_label, *g_meter, *g_status_label, *g_retry_btn, *g_logo;
static GtkCssProvider *g_css;
static GSettings *g_iface; /* org.gnome.desktop.interface, when present */
static guint g_tick_id, g_refresh_id, g_copied_id;

static gboolean g_opt_minimized, g_opt_portable;
static gint g_opt_port;
static int g_port = DOSPEKA_DEFAULT_PORT;

static char *g_settings_path;
static char *g_device_id;  /* "" = default output */
static char *g_if_ip, *g_if_name;
static gboolean g_minimize_on_connect = TRUE;
static gboolean g_migrated;

static ds_device g_devices[MAX_DEVICES];
static int g_ndevices = -1;
static ds_netif g_netifs[MAX_NETIFS];
static int g_nnetifs = -1;
static char g_address[128];
static ds_qr g_qr;
static int g_qr_ok;

static double g_meter_pos;
static int g_last_clients;
static int g_iconified, g_min_by_us;
static int g_updating; /* combo boxes are being refilled */
static int g_capture_running;
static char g_status_text[512];
static int g_status_error = -1;

/* Shared with the capture thread and guarded by g_lock. */
static GMutex g_lock;
static ds_server *g_server;
static char g_source_name[256];
static int g_source_rate;
static char g_capture_error[256];
static char g_server_error[256];

/* ---- colours -------------------------------------------------------------- */

typedef struct {
    const char *bg, *surface, *border, *text, *muted, *accent, *error;
} palette;

static const palette light_pal = {"#FFFFFF", "#F1F5F9", "#E2E8F0", "#0F172A", "#64748B", "#2563EB", "#DC2626"};
static const palette dark_pal = {"#111318", "#1B1F26", "#2B313B", "#E6EDF3", "#8B95A5", "#5B9BFF", "#F87171"};
static int g_dark;

static const palette *pal(void) { return g_dark ? &dark_pal : &light_pal; }

static void hex_rgb(const char *hex, double *r, double *g, double *b)
{
    unsigned v = (unsigned)strtoul(hex + 1, NULL, 16);
    *r = ((v >> 16) & 255) / 255.0;
    *g = ((v >> 8) & 255) / 255.0;
    *b = (v & 255) / 255.0;
}

/* Dark when the theme's own background is dark: this covers Adwaita-dark,
   GTK_THEME=...:dark and the prefer-dark setting alike. */
static int theme_is_dark(void)
{
    GtkWidget *probe = gtk_label_new(NULL);
    g_object_ref_sink(probe);
    GdkRGBA c;
    int dark = 0;
    if (gtk_style_context_lookup_color(gtk_widget_get_style_context(probe), "theme_bg_color", &c)) {
        dark = 0.2126 * c.red + 0.7152 * c.green + 0.0722 * c.blue < 0.5;
    } else {
        gboolean prefer = FALSE;
        char *name = NULL;
        g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", &prefer, "gtk-theme-name", &name, NULL);
        dark = prefer || (name && g_str_has_suffix(name, "-dark"));
        g_free(name);
    }
    g_object_unref(probe);
    return dark;
}

static void apply_css(void)
{
    g_dark = theme_is_dark();
    const palette *p = pal();
    char *css = g_strdup_printf(
        "window.ds-main { background-color: %s; color: %s; }\n"
        ".ds-title { font-weight: 700; font-size: 14pt; }\n"
        ".ds-muted { color: %s; }\n"
        ".ds-small { font-size: 9pt; }\n"
        ".ds-hint { font-size: 8.5pt; }\n"
        ".ds-section { font-weight: 600; font-size: 9.5pt; color: %s; }\n"
        ".ds-card { background-color: %s; border: 1px solid %s; border-radius: 12px; padding: %dpx; }\n"
        ".ds-address { font-family: monospace; }\n"
        ".ds-count { color: %s; font-weight: 700; }\n"
        ".ds-error { color: %s; }\n"
        "button.ds-primary { background-image: linear-gradient(to bottom, #3378F5, #1C4DC7);"
        " border: 1px solid #1C4DC7; color: #FFFFFF; text-shadow: none; box-shadow: none; -gtk-icon-shadow: none;"
        " font-weight: 600; min-height: 28px; }\n"
        "button.ds-primary:hover { background-image: linear-gradient(to bottom, #4787FF, #2458D6); }\n"
        "button.ds-primary:active { background-image: linear-gradient(to bottom, #1C4DC7, #1C4DC7); }\n"
        "button.ds-primary label { color: #FFFFFF; }\n"
        /* On the card, the window colour makes the button stand out. */
        "button.ds-copy { background-image: none; background-color: %s; border: 1px solid %s; color: %s;"
        " box-shadow: none; text-shadow: none; font-weight: 600; min-height: 28px; }\n"
        "button.ds-copy:hover { background-color: %s; }\n"
        "menubutton.ds-menu, button.ds-menu { padding: 4px; }\n"
        "button.ds-retry { padding: 0 10px; min-height: 0; }\n",
        p->bg, p->text, p->muted, p->muted, p->surface, p->border, CARD_PAD, p->accent, p->error, p->bg, p->border, p->text,
        p->border);
    gtk_css_provider_load_from_data(g_css, css, -1, NULL);
    g_free(css);
    if (g_meter) gtk_widget_queue_draw(g_meter);
}

static gboolean apply_css_idle(gpointer data)
{
    (void)data;
    apply_css();
    return G_SOURCE_REMOVE;
}

static void on_theme_notify(GObject *o, GParamSpec *ps, gpointer data)
{
    (void)o;
    (void)ps;
    (void)data;
    /* After GTK has loaded the new theme, so the probe sees it. */
    g_idle_add(apply_css_idle, NULL);
}

/* GTK 3 does not follow the desktop's light/dark choice by itself. */
static void follow_color_scheme(void)
{
    if (!g_iface) return;
    char *v = g_settings_get_string(g_iface, "color-scheme");
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", !g_strcmp0(v, "prefer-dark"), NULL);
    g_free(v);
}

static void on_color_scheme(GSettings *s, const char *key, gpointer data)
{
    (void)s;
    (void)key;
    (void)data;
    follow_color_scheme();
}

static void watch_color_scheme(void)
{
    GSettingsSchemaSource *src = g_settings_schema_source_get_default();
    GSettingsSchema *schema = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE) : NULL;
    if (!schema) return;
    if (g_settings_schema_has_key(schema, "color-scheme")) {
        g_iface = g_settings_new_full(schema, NULL, NULL);
        g_signal_connect(g_iface, "changed::color-scheme", G_CALLBACK(on_color_scheme), NULL);
        follow_color_scheme();
    }
    g_settings_schema_unref(schema);
}

/* ---- logo ----------------------------------------------------------------- */

static void free_pixels(guchar *pixels, gpointer data)
{
    (void)data;
    g_free(pixels);
}

static GdkPixbuf *icon_pixbuf(int size)
{
    guchar *rgba = g_malloc((gsize)size * (gsize)size * 4);
    ds_icon_render(size, 0.0, rgba); /* straight alpha RGBA, as GdkPixbuf wants */
    return gdk_pixbuf_new_from_data(rgba, GDK_COLORSPACE_RGB, TRUE, 8, size, size, size * 4, free_pixels, NULL);
}

static gboolean logo_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    static cairo_surface_t *surf;
    static int surf_scale;
    int scale = gtk_widget_get_scale_factor(w);
    if (!surf || surf_scale != scale) {
        if (surf) cairo_surface_destroy(surf);
        GdkPixbuf *pb = icon_pixbuf(LOGO_PX * scale);
        surf = gdk_cairo_surface_create_from_pixbuf(pb, scale, gtk_widget_get_window(w));
        g_object_unref(pb);
        surf_scale = scale;
    }
    cairo_set_source_surface(cr, surf, 0, 0);
    cairo_paint(cr);
    return FALSE;
}

/* ---- settings (~/.config/dospeka/settings.ini) ----------------------------- */

#define GROUP "dospeka"

static char *key_string(GKeyFile *k, const char *key)
{
    char *v = g_key_file_get_string(k, GROUP, key, NULL);
    return v ? v : g_strdup("");
}

static void settings_load(void)
{
    g_settings_path = g_build_filename(g_get_user_config_dir(), "dospeka", "settings.ini", NULL);
    GKeyFile *k = g_key_file_new();
    g_key_file_load_from_file(k, g_settings_path, G_KEY_FILE_NONE, NULL);
    g_device_id = key_string(k, "device");
    g_if_ip = key_string(k, "interface_ip");
    g_if_name = key_string(k, "interface_name");
    GError *e = NULL;
    gboolean b = g_key_file_get_boolean(k, GROUP, "minimize_on_connect", &e);
    g_minimize_on_connect = e ? TRUE : b;
    g_clear_error(&e);
    g_migrated = g_key_file_get_boolean(k, GROUP, "migrated", NULL);
    g_key_file_free(k);
}

static void settings_save(void)
{
    GKeyFile *k = g_key_file_new();
    g_key_file_set_string(k, GROUP, "device", g_device_id);
    g_key_file_set_string(k, GROUP, "interface_ip", g_if_ip);
    g_key_file_set_string(k, GROUP, "interface_name", g_if_name);
    g_key_file_set_boolean(k, GROUP, "minimize_on_connect", g_minimize_on_connect);
    g_key_file_set_boolean(k, GROUP, "migrated", g_migrated);
    char *dir = g_path_get_dirname(g_settings_path);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    g_key_file_save_to_file(k, g_settings_path, NULL);
    g_key_file_free(k);
}

/* ---- start on login (~/.config/autostart/dospeka.desktop) ----------------- */

static char *autostart_file(const char *name)
{
    return g_build_filename(g_get_user_config_dir(), "autostart", name, NULL);
}

static int autostart_enabled(void)
{
    char *path = autostart_file("dospeka.desktop");
    GKeyFile *k = g_key_file_new();
    int on = g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
    if (on) {
        GError *e = NULL;
        if (g_key_file_get_boolean(k, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_HIDDEN, NULL)) on = 0;
        gboolean en = g_key_file_get_boolean(k, G_KEY_FILE_DESKTOP_GROUP, "X-GNOME-Autostart-enabled", &e);
        if (!e && !en) on = 0;
        g_clear_error(&e);
    }
    g_key_file_free(k);
    g_free(path);
    return on;
}

/* The Exec value for this binary: plain "dospeka" for the packaged one,
   otherwise its absolute path, quoted by the Desktop Entry rules. */
static char *exec_command(void)
{
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (!exe || !strcmp(exe, "/usr/bin/dospeka")) {
        g_free(exe);
        return g_strdup("dospeka");
    }
    GString *s = g_string_new("\"");
    for (const char *c = exe; *c; c++) {
        if (*c == '"' || *c == '`' || *c == '$')
            g_string_append(s, "\\\\"); /* one backslash after the key file is read */
        if (*c == '\\') {
            g_string_append(s, "\\\\\\\\");
            continue;
        }
        if (*c == '%') g_string_append_c(s, '%');
        g_string_append_c(s, *c);
    }
    g_string_append_c(s, '"');
    g_free(exe);
    return g_string_free(s, FALSE);
}

static void autostart_set(int on)
{
    char *path = autostart_file("dospeka.desktop");
    if (on) {
        char *dir = g_path_get_dirname(path);
        g_mkdir_with_parents(dir, 0700);
        g_free(dir);
        char *exec = exec_command();
        char *text = g_strdup_printf("[Desktop Entry]\n"
                                     "Type=Application\n"
                                     "Name=Dospeka\n"
                                     "Comment=Play your PC's sound on any device with a browser\n"
                                     "Exec=%s --minimized\n"
                                     "Icon=dospeka\n"
                                     "Terminal=false\n"
                                     "X-GNOME-Autostart-enabled=true\n",
                                     exec);
        g_file_set_contents(path, text, -1, NULL);
        g_free(text);
        g_free(exec);
    } else {
        g_remove(path);
    }
    g_free(path);
}

/* DoBrowserSpeaker 1.0.1 had its own login entry; replace it with ours once. */
static void migrate(void)
{
    if (g_migrated) return;
    char *old = autostart_file("dobrowserspeaker.desktop");
    if (g_file_test(old, G_FILE_TEST_EXISTS)) {
        g_remove(old);
        autostart_set(1);
    }
    g_free(old);
    g_migrated = TRUE;
    settings_save();
}

/* ---- capture and server --------------------------------------------------- */

static void on_format(void *user, int sample_rate, int channels, const char *device_name)
{
    (void)user;
    (void)channels;
    g_mutex_lock(&g_lock);
    g_strlcpy(g_source_name, device_name ? device_name : "", sizeof g_source_name);
    g_source_rate = sample_rate;
    if (g_server) ds_server_set_source(g_server, sample_rate, g_source_name);
    g_mutex_unlock(&g_lock);
}

static void on_audio(void *user, const float *frames, size_t count, int channels)
{
    (void)user;
    g_mutex_lock(&g_lock);
    if (g_server) ds_server_push(g_server, frames, count, channels);
    g_mutex_unlock(&g_lock);
}

static void on_capture_error(void *user, const char *message)
{
    (void)user;
    g_mutex_lock(&g_lock);
    g_strlcpy(g_capture_error, message ? message : "", sizeof g_capture_error);
    g_mutex_unlock(&g_lock);
}

static void start_capture(void)
{
    static const ds_capture_events ev = {NULL, on_format, on_audio, on_capture_error};
    char err[256];
    g_mutex_lock(&g_lock);
    g_capture_error[0] = 0;
    g_mutex_unlock(&g_lock);
    g_capture_running = ds_capture_start(g_device_id, &ev, err, sizeof err);
    if (!g_capture_running) on_capture_error(NULL, err);
}

static void start_server(void)
{
    char host[256], err[256] = "";
    ds_host_name(host, sizeof host);
    ds_server *s = ds_server_start(g_port, host, err, sizeof err);
    g_mutex_lock(&g_lock);
    g_server = s;
    if (s && g_source_rate) ds_server_set_source(s, g_source_rate, g_source_name);
    g_strlcpy(g_server_error, s ? "" : (err[0] ? err : "Could not start the server."), sizeof g_server_error);
    g_mutex_unlock(&g_lock);
    gtk_widget_set_visible(g_retry_btn, s == NULL);
}

static void on_retry(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    if (!g_server) start_server();
}

/* ---- sound source --------------------------------------------------------- */

static void fill_devices(void)
{
    static ds_device devs[MAX_DEVICES];
    int n = ds_capture_list(devs, MAX_DEVICES);
    int same = n == g_ndevices;
    for (int i = 0; same && i < n; i++)
        same = !strcmp(devs[i].id, g_devices[i].id) && !strcmp(devs[i].name, g_devices[i].name);
    if (same) return;
    memcpy(g_devices, devs, sizeof devs);
    g_ndevices = n;

    g_updating = 1;
    GtkComboBoxText *c = GTK_COMBO_BOX_TEXT(g_device_combo);
    gtk_combo_box_text_remove_all(c);
    int found = 0;
    for (int i = 0; i < n; i++) {
        char *id = g_strconcat("d:", devs[i].id, NULL);
        gtk_combo_box_text_append(c, id, devs[i].name);
        g_free(id);
        if (!strcmp(devs[i].id, g_device_id)) found = 1;
    }
    char *want = g_strconcat("d:", g_device_id, NULL);
    if (!found) gtk_combo_box_text_append(c, want, "Saved output (not connected)");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), want);
    g_free(want);
    g_updating = 0;
}

static void on_device_changed(GtkComboBox *combo, gpointer data)
{
    (void)data;
    if (g_updating) return;
    const char *id = gtk_combo_box_get_active_id(combo);
    if (!id || strncmp(id, "d:", 2) || !strcmp(id + 2, g_device_id)) return;
    g_free(g_device_id);
    g_device_id = g_strdup(id + 2);
    settings_save();
    start_capture();
}

/* ---- network and join address --------------------------------------------- */

/* The card has a fixed width, so a long address gets a smaller font
   instead of widening the window. Sizes are in tenths of a point. */
static void fit_address(void)
{
    static const int sizes[] = {105, 100, 95, 90, 85, 80, 75, 70};
    PangoAttrList *attrs = NULL;
    for (size_t i = 0; i < G_N_ELEMENTS(sizes); i++) {
        if (attrs) pango_attr_list_unref(attrs);
        attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_size_new(sizes[i] * PANGO_SCALE / 10));
        PangoLayout *layout = gtk_widget_create_pango_layout(g_addr_label, g_address);
        pango_layout_set_attributes(layout, attrs);
        int w = 0;
        pango_layout_get_pixel_size(layout, &w, NULL);
        g_object_unref(layout);
        if (w <= ADDR_MAX_W) break;
    }
    gtk_label_set_attributes(GTK_LABEL(g_addr_label), attrs);
    pango_attr_list_unref(attrs);
}

static void update_address(void)
{
    int i = gtk_combo_box_get_active(GTK_COMBO_BOX(g_net_combo));
    if (i < 0 || i >= g_nnetifs) return;
    char addr[128];
    snprintf(addr, sizeof addr, "http://%s:%d", g_netifs[i].ip, g_port);
    if (!strcmp(addr, g_address)) return;
    g_strlcpy(g_address, addr, sizeof g_address);
    gtk_label_set_text(GTK_LABEL(g_addr_label), g_address);
    fit_address();
    g_qr_ok = ds_qr_encode((const unsigned char *)g_address, strlen(g_address), &g_qr);
    gtk_widget_queue_draw(g_qr_area);
}

static void fill_netifs(void)
{
    static ds_netif nets[MAX_NETIFS];
    int n = ds_netif_list(nets, MAX_NETIFS);
    int same = n == g_nnetifs;
    for (int i = 0; same && i < n; i++)
        same = !strcmp(nets[i].ip, g_netifs[i].ip) && !strcmp(nets[i].name, g_netifs[i].name);
    if (same) return;
    memcpy(g_netifs, nets, sizeof nets);
    g_nnetifs = n;

    /* Keep the saved choice: the same adapter and address, else the same
       adapter (its address changed), else the same address, else the
       default route. */
    int pick = -1;
    for (int i = 0; pick < 0 && i < n; i++)
        if (!strcmp(nets[i].ip, g_if_ip) && !strcmp(nets[i].name, g_if_name)) pick = i;
    for (int i = 0; pick < 0 && g_if_name[0] && i < n; i++)
        if (!strcmp(nets[i].name, g_if_name)) pick = i;
    for (int i = 0; pick < 0 && g_if_ip[0] && i < n; i++)
        if (!strcmp(nets[i].ip, g_if_ip)) pick = i;
    if (pick < 0) pick = 0;

    g_updating = 1;
    GtkComboBoxText *c = GTK_COMBO_BOX_TEXT(g_net_combo);
    gtk_combo_box_text_remove_all(c);
    for (int i = 0; i < n; i++) {
        char *text = g_strdup_printf("%s  ·  %s", nets[i].name, nets[i].ip);
        gtk_combo_box_text_append_text(c, text);
        g_free(text);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(c), pick);
    g_updating = 0;
    update_address();
}

static void on_net_changed(GtkComboBox *combo, gpointer data)
{
    (void)data;
    if (g_updating) return;
    int i = gtk_combo_box_get_active(combo);
    if (i < 0 || i >= g_nnetifs) return;
    g_free(g_if_ip);
    g_free(g_if_name);
    g_if_ip = g_strdup(g_netifs[i].ip);
    g_if_name = g_strdup(g_netifs[i].name);
    settings_save();
    update_address();
}

/* Drawn in device pixels with a whole number of pixels per module, so the
   code stays sharp at every scale factor. */
static gboolean qr_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    if (!g_qr_ok) return FALSE;
    int scale = gtk_widget_get_scale_factor(w);
    int wpx = gtk_widget_get_allocated_width(w) * scale;
    int hpx = gtk_widget_get_allocated_height(w) * scale;
    int side = wpx < hpx ? wpx : hpx;
    int n = g_qr.size + 2 * QR_QUIET;
    int m = side / n > 0 ? side / n : 1;
    int total = m * n, ox = (wpx - total) / 2, oy = (hpx - total) / 2;

    cairo_save(cr);
    cairo_scale(cr, 1.0 / scale, 1.0 / scale);
    double r = m * 1.5; /* rounded corners stay inside the quiet zone */
    cairo_new_sub_path(cr);
    cairo_arc(cr, ox + total - r, oy + r, r, -G_PI / 2, 0);
    cairo_arc(cr, ox + total - r, oy + total - r, r, 0, G_PI / 2);
    cairo_arc(cr, ox + r, oy + total - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, ox + r, oy + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_fill(cr);

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_source_rgb(cr, 0x0F / 255.0, 0x17 / 255.0, 0x2A / 255.0);
    for (int y = 0; y < g_qr.size; y++)
        for (int x = 0; x < g_qr.size; x++)
            if (ds_qr_dark(&g_qr, x, y)) cairo_rectangle(cr, ox + (x + QR_QUIET) * m, oy + (y + QR_QUIET) * m, m, m);
    cairo_fill(cr);
    cairo_restore(cr);
    return FALSE;
}

static gboolean copied_done(gpointer data)
{
    (void)data;
    gtk_button_set_label(GTK_BUTTON(g_copy_btn), "Copy address");
    g_copied_id = 0;
    return G_SOURCE_REMOVE;
}

static void on_copy(GtkButton *b, gpointer data)
{
    (void)data;
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), g_address, -1);
    gtk_button_set_label(b, "Copied");
    if (g_copied_id) g_source_remove(g_copied_id);
    g_copied_id = g_timeout_add(1500, copied_done, NULL);
}

static void on_tone(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    g_mutex_lock(&g_lock);
    if (g_server) ds_server_test_tone(g_server);
    g_mutex_unlock(&g_lock);
}

/* ---- status --------------------------------------------------------------- */

static void rounded_bar(cairo_t *cr, double x, double y, double w, double h)
{
    double r = h / 2;
    if (w < h) w = h;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, G_PI / 2);
    cairo_arc(cr, x + r, y + r, r, G_PI / 2, 3 * G_PI / 2);
    cairo_close_path(cr);
}

static gboolean meter_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    double width = gtk_widget_get_allocated_width(w), height = gtk_widget_get_allocated_height(w);
    double r, g, b;
    hex_rgb(pal()->border, &r, &g, &b);
    cairo_set_source_rgb(cr, r, g, b);
    rounded_bar(cr, 0, 0, width, height);
    cairo_fill(cr);
    if (g_meter_pos > 0.004) {
        cairo_pattern_t *grad = cairo_pattern_create_linear(0, 0, width, 0);
        cairo_pattern_add_color_stop_rgb(grad, 0, ds_icon_top[0], ds_icon_top[1], ds_icon_top[2]);
        cairo_pattern_add_color_stop_rgb(grad, 1, ds_icon_bottom[0], ds_icon_bottom[1], ds_icon_bottom[2]);
        cairo_set_source(cr, grad);
        rounded_bar(cr, 0, 0, width * g_meter_pos, height);
        cairo_fill(cr);
        cairo_pattern_destroy(grad);
    }
    return FALSE;
}

static void format_rate(int rate, char *out, size_t n)
{
    if (rate % 1000 == 0)
        snprintf(out, n, "%d kHz", rate / 1000);
    else
        snprintf(out, n, "%.1f kHz", rate / 1000.0);
}

static void set_status(const char *text, int error)
{
    if (strcmp(text, g_status_text)) {
        g_strlcpy(g_status_text, text, sizeof g_status_text);
        gtk_label_set_text(GTK_LABEL(g_status_label), text);
        gtk_widget_set_tooltip_text(g_status_label, text);
    }
    if (error != g_status_error) {
        GtkStyleContext *sc = gtk_widget_get_style_context(g_status_label);
        if (error) {
            gtk_style_context_remove_class(sc, "ds-muted");
            gtk_style_context_add_class(sc, "ds-error");
        } else {
            gtk_style_context_remove_class(sc, "ds-error");
            gtk_style_context_add_class(sc, "ds-muted");
        }
        g_status_error = error;
    }
}

static void update_status(const ds_server_info *info)
{
    char name[256], cap_err[256], srv_err[256], text[512];
    int rate;
    g_mutex_lock(&g_lock);
    g_strlcpy(name, g_source_name, sizeof name);
    g_strlcpy(cap_err, g_capture_error, sizeof cap_err);
    g_strlcpy(srv_err, g_server_error, sizeof srv_err);
    rate = g_source_rate;
    g_mutex_unlock(&g_lock);

    if (srv_err[0]) {
        set_status(srv_err, 1);
        return;
    }
    if (cap_err[0]) {
        set_status(cap_err, 1);
        return;
    }
    if (!name[0]) {
        char *active = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(g_device_combo));
        g_strlcpy(name, active ? active : "Default output", sizeof name);
        g_free(active);
    }
    if (info->sample_rate) rate = info->sample_rate;
    const char *state = info->has_signal || info->tone_playing ? "streaming" : rate ? "quiet" : "waiting for sound";
    if (rate) {
        char khz[32];
        format_rate(rate, khz, sizeof khz);
        snprintf(text, sizeof text, "%s  ·  %s  ·  %s", name, khz, state);
    } else {
        snprintf(text, sizeof text, "%s  ·  %s", name, state);
    }
    set_status(text, 0);
}

static gboolean tick(gpointer data)
{
    (void)data;
    ds_server_info info;
    memset(&info, 0, sizeof info);
    info.level_db = -100;
    g_mutex_lock(&g_lock);
    if (g_server) ds_server_get_info(g_server, &info);
    g_mutex_unlock(&g_lock);

    char count[64];
    if (info.clients == 0)
        snprintf(count, sizeof count, "No devices listening");
    else if (info.clients == 1)
        snprintf(count, sizeof count, "1 device listening");
    else
        snprintf(count, sizeof count, "%d devices listening", info.clients);
    if (strcmp(count, gtk_label_get_text(GTK_LABEL(g_count_label)))) gtk_label_set_text(GTK_LABEL(g_count_label), count);

    if (info.clients > 0 && g_last_clients == 0 && g_minimize_on_connect && !g_iconified) {
        gtk_window_iconify(GTK_WINDOW(g_win));
        g_min_by_us = 1;
    } else if (info.clients == 0 && g_last_clients > 0 && g_min_by_us) {
        gtk_window_present(GTK_WINDOW(g_win));
        g_min_by_us = 0;
    }
    g_last_clients = info.clients;

    /* Fast attack, slow release, like a VU meter. */
    double target = info.has_signal || info.tone_playing ? ds_meter_pos(info.level_db) : 0.0;
    double pos = target > g_meter_pos ? g_meter_pos + (target - g_meter_pos) * 0.7 : MAX(target, g_meter_pos - 0.035);
    if (fabs(pos - g_meter_pos) > 0.001 || (pos == 0 && g_meter_pos != 0)) {
        g_meter_pos = pos;
        gtk_widget_queue_draw(g_meter);
    }
    update_status(&info);
    return G_SOURCE_CONTINUE;
}

static gboolean refresh(gpointer data)
{
    (void)data;
    fill_netifs();
    fill_devices();
    if (!g_capture_running) start_capture(); /* the sound system was not up yet */
    return G_SOURCE_CONTINUE;
}

/* ---- menu ----------------------------------------------------------------- */

static void on_autostart(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)data;
    autostart_set(g_variant_get_boolean(v));
    g_simple_action_set_state(a, g_variant_new_boolean(autostart_enabled()));
}

static void on_minimize_opt(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)data;
    g_minimize_on_connect = g_variant_get_boolean(v);
    g_simple_action_set_state(a, v);
    settings_save();
}

static void on_project(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)a;
    (void)v;
    (void)data;
    gtk_show_uri_on_window(GTK_WINDOW(g_win), DOSPEKA_URL, GDK_CURRENT_TIME, NULL);
}

static void on_about(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)a;
    (void)v;
    (void)data;
    GdkPixbuf *logo = icon_pixbuf(96 * gtk_widget_get_scale_factor(g_win));
    if (gtk_widget_get_scale_factor(g_win) > 1) {
        GdkPixbuf *small = gdk_pixbuf_scale_simple(logo, 96, 96, GDK_INTERP_HYPER);
        g_object_unref(logo);
        logo = small;
    }
    gtk_show_about_dialog(GTK_WINDOW(g_win), "program-name", DOSPEKA_NAME, "version", DOSPEKA_VERSION_STR, "comments",
                          "Plays your PC's sound on any device with a browser.", "website", DOSPEKA_URL,
                          "website-label", "Project page", "license-type", GTK_LICENSE_GPL_3_0_ONLY, "copyright",
                          "Copyright © 2026 Dogukan Sahil and Dospeka contributors", "logo", logo, NULL);
    g_object_unref(logo);
}

static GtkWidget *build_menu_button(void)
{
    GSimpleAction *a = g_simple_action_new_stateful("autostart", NULL, g_variant_new_boolean(autostart_enabled()));
    g_signal_connect(a, "change-state", G_CALLBACK(on_autostart), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_win), G_ACTION(a));
    g_object_unref(a);
    a = g_simple_action_new_stateful("minimize", NULL, g_variant_new_boolean(g_minimize_on_connect));
    g_signal_connect(a, "change-state", G_CALLBACK(on_minimize_opt), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_win), G_ACTION(a));
    g_object_unref(a);
    a = g_simple_action_new("project", NULL);
    g_signal_connect(a, "activate", G_CALLBACK(on_project), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_win), G_ACTION(a));
    g_object_unref(a);
    a = g_simple_action_new("about", NULL);
    g_signal_connect(a, "activate", G_CALLBACK(on_about), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_win), G_ACTION(a));
    g_object_unref(a);

    GMenu *menu = g_menu_new(), *s1 = g_menu_new(), *s2 = g_menu_new();
    g_menu_append(s1, "Start on login", "win.autostart");
    g_menu_append(s1, "Minimize when a device connects", "win.minimize");
    g_menu_append(s2, "Open project page", "win.project");
    g_menu_append(s2, "About Dospeka", "win.about");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(s1));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(s2));
    g_object_unref(s1);
    g_object_unref(s2);

    GtkWidget *mb = gtk_menu_button_new();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(mb), G_MENU_MODEL(menu));
    gtk_menu_button_set_use_popover(GTK_MENU_BUTTON(mb), TRUE);
    gtk_button_set_image(GTK_BUTTON(mb), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_button_set_relief(GTK_BUTTON(mb), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(mb, "Menu");
    gtk_widget_set_valign(mb, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(mb), "ds-menu");
    g_object_unref(menu);
    return mb;
}

/* ---- window --------------------------------------------------------------- */

static void add_class(GtkWidget *w, const char *cls) { gtk_style_context_add_class(gtk_widget_get_style_context(w), cls); }

static GtkWidget *left_label(const char *text, const char *cls1, const char *cls2)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    if (cls1) add_class(l, cls1);
    if (cls2) add_class(l, cls2);
    return l;
}

/* Long device names are cut instead of widening the fixed window. */
static GtkWidget *new_combo(void)
{
    GtkWidget *c = gtk_combo_box_text_new();
    GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(c));
    for (GList *l = cells; l; l = l->next)
        g_object_set(l->data, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 10, "max-width-chars", 40, NULL);
    g_list_free(cells);
    return c;
}

static GtkWidget *section(GtkWidget *parent, const char *title, GtkWidget *child)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(box), left_label(title, "ds-section", NULL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), child, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(parent), box, FALSE, FALSE, 0);
    return box;
}

static gboolean on_window_state(GtkWidget *w, GdkEventWindowState *e, gpointer data)
{
    (void)w;
    (void)data;
    /* Only a real change of the iconified bit counts: Wayland reports focus
       and tiling changes here but never minimizing. */
    if (!(e->changed_mask & GDK_WINDOW_STATE_ICONIFIED)) return FALSE;
    g_iconified = (e->new_window_state & GDK_WINDOW_STATE_ICONIFIED) != 0;
    if (!g_iconified) g_min_by_us = 0; /* restored, by us or by the user */
    return FALSE;
}

static gboolean clear_focus(gpointer data)
{
    (void)data;
    /* Otherwise the selectable address gets the focus with all text
       selected. */
    gtk_window_set_focus(GTK_WINDOW(g_win), NULL);
    return G_SOURCE_REMOVE;
}

static GtkWidget *build_header(void)
{
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    g_logo = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_logo, LOGO_PX, LOGO_PX);
    gtk_widget_set_valign(g_logo, GTK_ALIGN_CENTER);
    g_signal_connect(g_logo, "draw", G_CALLBACK(logo_draw), NULL);
    gtk_box_pack_start(GTK_BOX(head), g_logo, FALSE, FALSE, 0);
    GtkWidget *title = left_label(DOSPEKA_NAME, "ds-title", NULL);
    gtk_box_pack_start(GTK_BOX(head), title, FALSE, FALSE, 0);
    GtkWidget *ver = left_label(DOSPEKA_VERSION_STR, "ds-muted", "ds-small");
    gtk_widget_set_valign(ver, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(ver, 4);
    gtk_box_pack_start(GTK_BOX(head), ver, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(head), build_menu_button(), FALSE, FALSE, 0);
    return head;
}

/* Left column: the QR code, the address and "Copy address". */
static GtkWidget *build_join_card(void)
{
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    add_class(card, "ds-card");
    gtk_widget_set_size_request(card, CARD_W, -1);
    g_qr_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_qr_area, QR_PX, QR_PX);
    gtk_widget_set_halign(g_qr_area, GTK_ALIGN_CENTER);
    g_signal_connect(g_qr_area, "draw", G_CALLBACK(qr_draw), NULL);
    gtk_box_pack_start(GTK_BOX(card), g_qr_area, FALSE, FALSE, 0); /* the code at the top */
    g_addr_label = gtk_label_new("");
    gtk_label_set_selectable(GTK_LABEL(g_addr_label), TRUE);
    gtk_label_set_justify(GTK_LABEL(g_addr_label), GTK_JUSTIFY_CENTER);
    add_class(g_addr_label, "ds-address");
    g_copy_btn = gtk_button_new_with_label("Copy address");
    add_class(g_copy_btn, "ds-copy");
    g_signal_connect(g_copy_btn, "clicked", G_CALLBACK(on_copy), NULL);
    gtk_box_pack_end(GTK_BOX(card), g_copy_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(card), g_addr_label, FALSE, FALSE, 0); /* just above the button */
    return card;
}

/* Right column: the choices and the test tone on top, the status and the
   hint at the bottom, level with the card's edges. */
static GtkWidget *build_controls(void)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_hexpand(col, TRUE);

    g_device_combo = new_combo();
    g_signal_connect(g_device_combo, "changed", G_CALLBACK(on_device_changed), NULL);
    section(col, "Sound source", g_device_combo);
    g_net_combo = new_combo();
    g_signal_connect(g_net_combo, "changed", G_CALLBACK(on_net_changed), NULL);
    section(col, "Network", g_net_combo);
    g_tone_btn = gtk_button_new_with_label("Test tone");
    add_class(g_tone_btn, "ds-primary");
    gtk_widget_set_halign(g_tone_btn, GTK_ALIGN_START);
    gtk_widget_set_size_request(g_tone_btn, 140, -1);
    g_signal_connect(g_tone_btn, "clicked", G_CALLBACK(on_tone), NULL);
    gtk_box_pack_start(GTK_BOX(col), g_tone_btn, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new("Open the address on a device on the same network, or scan the code.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(hint), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 50); /* one line when it fits, never wider */
    add_class(hint, "ds-muted");
    add_class(hint, "ds-hint");
    gtk_box_pack_end(GTK_BOX(col), hint, FALSE, FALSE, 0);

    GtkWidget *status = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    g_count_label = left_label("No devices listening", "ds-count", NULL);
    gtk_box_pack_start(GTK_BOX(row), g_count_label, TRUE, TRUE, 0);
    g_retry_btn = gtk_button_new_with_label("Retry");
    gtk_widget_set_no_show_all(g_retry_btn, TRUE);
    gtk_widget_set_valign(g_retry_btn, GTK_ALIGN_CENTER);
    add_class(g_retry_btn, "ds-retry");
    add_class(g_retry_btn, "ds-small");
    g_signal_connect(g_retry_btn, "clicked", G_CALLBACK(on_retry), NULL);
    gtk_box_pack_end(GTK_BOX(row), g_retry_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), row, FALSE, FALSE, 0);
    g_meter = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_meter, -1, 6);
    gtk_widget_set_margin_top(g_meter, 8);
    g_signal_connect(g_meter, "draw", G_CALLBACK(meter_draw), NULL);
    gtk_box_pack_start(GTK_BOX(status), g_meter, FALSE, FALSE, 0);
    g_status_label = left_label("", "ds-small", NULL);
    gtk_label_set_line_wrap(GTK_LABEL(g_status_label), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(g_status_label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(g_status_label), 2);
    gtk_label_set_ellipsize(GTK_LABEL(g_status_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(g_status_label), 50);
    gtk_box_pack_start(GTK_BOX(status), g_status_label, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), status, FALSE, FALSE, 0);
    return col;
}

static void build_window(GtkApplication *app)
{
    g_win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_win), DOSPEKA_NAME);
    gtk_window_set_resizable(GTK_WINDOW(g_win), FALSE);
    add_class(g_win, "ds-main");
    GList *icons = NULL;
    static const int sizes[] = {16, 32, 48, 64, 128, 256};
    for (size_t i = 0; i < G_N_ELEMENTS(sizes); i++) icons = g_list_append(icons, icon_pixbuf(sizes[i]));
    gtk_window_set_icon_list(GTK_WINDOW(g_win), icons);
    g_list_free_full(icons, g_object_unref);
    g_signal_connect(g_win, "window-state-event", G_CALLBACK(on_window_state), NULL);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(root, WIN_W - 2 * PAD, WIN_H - 2 * PAD);
    g_object_set(root, "margin", PAD, NULL);
    gtk_container_add(GTK_CONTAINER(g_win), root);
    gtk_box_pack_start(GTK_BOX(root), build_header(), FALSE, FALSE, 0);

    GtkWidget *cols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, GAP);
    gtk_box_pack_start(GTK_BOX(cols), build_join_card(), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cols), build_controls(), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), cols, TRUE, TRUE, 0);
}

/* ---- application ---------------------------------------------------------- */

static void on_activate(GApplication *app, gpointer data)
{
    (void)data;
    if (g_win) { /* a second start, or the desktop launching us again */
        gtk_window_present(GTK_WINDOW(g_win));
        return;
    }
    build_window(GTK_APPLICATION(app));
    apply_css();
    fill_netifs();
    fill_devices();
    start_server();
    start_capture();
    g_tick_id = g_timeout_add(60, tick, NULL);
    g_refresh_id = g_timeout_add_seconds(5, refresh, NULL);
    tick(NULL);
    if (g_opt_minimized) gtk_window_iconify(GTK_WINDOW(g_win));
    gtk_widget_show_all(g_win);
    g_idle_add(clear_focus, NULL);
}

/* SIGTERM and SIGINT (logout, kill, Ctrl+C) end through "shutdown", so
   listeners get a proper close. */
static gboolean on_signal(gpointer data)
{
    (void)data;
    g_application_quit(G_APPLICATION(g_app));
    return G_SOURCE_REMOVE;
}

static void on_startup(GApplication *app, gpointer data)
{
    (void)app;
    (void)data;
    g_unix_signal_add(SIGTERM, on_signal, NULL);
    g_unix_signal_add(SIGINT, on_signal, NULL);
    gtk_window_set_default_icon_name("dospeka");
    settings_load();
    migrate();
    if (g_opt_port > 0) g_port = g_opt_port;
    g_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(g_css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    watch_color_scheme();
    GtkSettings *gs = gtk_settings_get_default();
    g_signal_connect(gs, "notify::gtk-theme-name", G_CALLBACK(on_theme_notify), NULL);
    g_signal_connect(gs, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(on_theme_notify), NULL);
}

static void on_shutdown(GApplication *app, gpointer data)
{
    (void)app;
    (void)data;
    if (g_tick_id) g_source_remove(g_tick_id);
    if (g_refresh_id) g_source_remove(g_refresh_id);
    if (g_copied_id) g_source_remove(g_copied_id);
    g_tick_id = g_refresh_id = g_copied_id = 0;
    ds_capture_stop();
    g_mutex_lock(&g_lock);
    ds_server *s = g_server;
    g_server = NULL;
    g_mutex_unlock(&g_lock);
    if (s) ds_server_stop(s);
    if (g_iface) g_object_unref(g_iface);
    g_iface = NULL;
}

static gint on_local_options(GApplication *app, GVariantDict *opts, gpointer data)
{
    (void)app;
    (void)opts;
    (void)data;
    if (g_opt_port < 0 || g_opt_port > 65535) {
        fprintf(stderr, "dospeka: --port needs a number from 1 to 65535\n");
        return 2;
    }
    return -1; /* go on: start, or activate the running copy */
}

int main(int argc, char **argv)
{
    static const GOptionEntry options[] = {
        {"minimized", 0, 0, G_OPTION_ARG_NONE, &g_opt_minimized, "Start with the window minimized", NULL},
        {"port", 0, 0, G_OPTION_ARG_INT, &g_opt_port, "Listen on port N (default 8765)", "N"},
        {"portable", 0, 0, G_OPTION_ARG_NONE, &g_opt_portable, "Accepted for compatibility; no effect on Linux", NULL},
        {NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL}};
    g_set_prgname("dospeka");
    g_set_application_name(DOSPEKA_NAME);
#if GLIB_CHECK_VERSION(2, 74, 0)
    g_app = gtk_application_new(APP_ID, G_APPLICATION_DEFAULT_FLAGS);
#else
    g_app = gtk_application_new(APP_ID, G_APPLICATION_FLAGS_NONE);
#endif
    g_application_add_main_option_entries(G_APPLICATION(g_app), options);
    g_signal_connect(g_app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
    g_signal_connect(g_app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(g_app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(g_app, "shutdown", G_CALLBACK(on_shutdown), NULL);
    int status = g_application_run(G_APPLICATION(g_app), argc, argv);
    g_object_unref(g_app);
    return status;
}
