/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Per-user settings under HKEY_CURRENT_USER\Software\Dospeka, and the
 * "Start with Windows" entry under ...\CurrentVersion\Run.
 */
#ifndef DS_WIN32_SETTINGS_H
#define DS_WIN32_SETTINGS_H

#include <windows.h>
#include "util.h"

#define SETTINGS_KEY L"Software\\Dospeka"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE L"Dospeka"
#define RUN_VALUE_OLD L"DoBrowserSpeaker" /* 1.0.1 */

typedef struct app_settings {
    char device[512];       /* capture device id (UTF-8); "" = default output */
    char device_name[256];  /* its name when last seen, shown while it is away */
    char iface_ip[48];      /* chosen network adapter, by address ... */
    char iface_name[128];   /* ... and by name (the address may change) */
    int minimize_on_connect;
    int install_offer_declined;
    int migrated;           /* the 1.0.1 autostart entry has been handled */
} app_settings;

void settings_load(app_settings *s);
void settings_save(const app_settings *s);

/* Autostart. The command is "<exe>" --minimized. */
int autostart_enabled(void);
int autostart_set(const WCHAR *exe);
void autostart_remove(void);
/* Repoints an existing entry at exe when it names another file. */
void autostart_refresh(const WCHAR *exe);
/* Takes over the 1.0.1 entry: when "DoBrowserSpeaker" exists it is removed
 * and Dospeka's own entry is created. Returns 1 when that happened. */
int autostart_migrate(const WCHAR *exe);

#endif
