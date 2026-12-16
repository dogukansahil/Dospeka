/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Lists the computer's IPv4 addresses and guesses what kind of adapter
 * each one belongs to, so the user is offered the address a phone on the
 * same Wi-Fi can actually reach. Only reads system tables; sends nothing.
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine/netif.h"

static void copy_str(char *dst, size_t n, const char *src) {
    size_t l = strlen(src);
    if (l >= n) l = n - 1;
    memcpy(dst, src, l);
    dst[l] = '\0';
}

/* Formats a network-order IPv4 address; returns 0 for loopback and
 * link-local addresses, which are useless to a phone. */
static int format_ip(const unsigned char *a, char *out, size_t n) {
    if (a[0] == 127 || a[0] == 0 || (a[0] == 169 && a[1] == 254)) return 0;
    snprintf(out, n, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
    return 1;
}

/* The order to offer: the default route first, then Ethernet, Wi-Fi,
 * anything else, and virtual adapters last. */
static int rank(const ds_netif *f) {
    if (f->is_default) return 0;
    switch (f->kind) {
    case DS_NETIF_ETHERNET: return 1;
    case DS_NETIF_WIFI: return 2;
    case DS_NETIF_VIRTUAL: return 4;
    default: return 3;
    }
}

/* Stable insertion sort: the system's own order is kept within a rank. */
static void sort_entries(ds_netif *v, int n) {
    int i, j;
    for (i = 1; i < n; i++) {
        ds_netif t = v[i];
        for (j = i; j > 0 && rank(&v[j - 1]) > rank(&t); j--) v[j] = v[j - 1];
        v[j] = t;
    }
}

static int finish(ds_netif *out, int count, int max) {
    if (count == 0 && max > 0) {
        memset(&out[0], 0, sizeof out[0]);
        copy_str(out[0].name, sizeof out[0].name, "Loopback");
        copy_str(out[0].ip, sizeof out[0].ip, "127.0.0.1");
        out[0].kind = DS_NETIF_OTHER;
        return 1;
    }
    sort_entries(out, count);
    return count;
}

#ifdef _WIN32

/* Case-insensitive substring search in ASCII. */
static int has_word(const char *s, const char *word) {
    size_t n = strlen(word), i, j;
    for (i = 0; s[i]; i++) {
        for (j = 0; j < n && s[i + j]; j++) {
            if (tolower((unsigned char)s[i + j]) != tolower((unsigned char)word[j])) break;
        }
        if (j == n) return 1;
    }
    return 0;
}

static int is_virtual_win(const char *desc, const char *name) {
    static const char *const words[] = {"Hyper-V", "vEthernet", "VMware", "VirtualBox", "TAP-", "TAP ",
                                        "WireGuard", "Tailscale", "ZeroTier", "WSL", "Docker", "Npcap Loopback",
                                        "Virtual", "VPN", NULL};
    int i;
    for (i = 0; words[i]; i++) {
        if (has_word(desc, words[i]) || has_word(name, words[i])) return 1;
    }
    return 0;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t n) {
    out[0] = '\0';
    if (w && WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) <= 0) out[0] = '\0';
    out[n - 1] = '\0';
}

int ds_netif_list(ds_netif *out, int max) {
    ULONG size = 16384, flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    IP_ADAPTER_ADDRESSES *list = NULL, *a;
    DWORD best = 0, rc = ERROR_BUFFER_OVERFLOW;
    struct sockaddr_in probe;
    int count = 0, tries;

    /* Which adapter the system would use toward the Internet. This only
     * asks the routing table; nothing is sent to 8.8.8.8. */
    memset(&probe, 0, sizeof probe);
    probe.sin_family = AF_INET;
    probe.sin_addr.s_addr = htonl(0x08080808u);
    if (GetBestInterfaceEx((struct sockaddr *)&probe, &best) != NO_ERROR) best = 0;

    for (tries = 0; tries < 4 && rc == ERROR_BUFFER_OVERFLOW; tries++) {
        free(list);
        list = malloc(size);
        if (!list) return finish(out, 0, max);
        rc = GetAdaptersAddresses(AF_INET, flags, NULL, list, &size);
    }
    if (rc != NO_ERROR) {
        free(list);
        return finish(out, 0, max);
    }

    for (a = list; a && count < max; a = a->Next) {
        IP_ADAPTER_UNICAST_ADDRESS *u;
        char desc[256], name[128];
        int kind;
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        wide_to_utf8(a->Description, desc, sizeof desc);
        wide_to_utf8(a->FriendlyName, name, sizeof name);
        if (a->IfType == IF_TYPE_IEEE80211) kind = DS_NETIF_WIFI;
        else if (a->IfType == IF_TYPE_ETHERNET_CSMACD) kind = DS_NETIF_ETHERNET;
        else if (a->IfType == IF_TYPE_TUNNEL || a->IfType == IF_TYPE_PPP) kind = DS_NETIF_VIRTUAL;
        else kind = DS_NETIF_OTHER;
        /* Hyper-V switches, VPNs, VM host adapters and the hotspot adapter
         * report Ethernet or Wi-Fi. */
        if (is_virtual_win(desc, name)) kind = DS_NETIF_VIRTUAL;
        for (u = a->FirstUnicastAddress; u && count < max; u = u->Next) {
            const struct sockaddr_in *sin;
            ds_netif *f = &out[count];
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            sin = (const struct sockaddr_in *)u->Address.lpSockaddr;
            memset(f, 0, sizeof *f);
            if (!format_ip((const unsigned char *)&sin->sin_addr, f->ip, sizeof f->ip)) continue;
            copy_str(f->name, sizeof f->name, name[0] ? name : desc);
            f->kind = kind;
            f->is_default = best != 0 && a->IfIndex == best;
            count++;
        }
    }
    free(list);
    return finish(out, count, max);
}

#else /* POSIX */

static int is_virtual_posix(const char *name) {
    static const char *const prefixes[] = {"docker", "veth", "br-", "virbr", "vmnet", "vboxnet", "tun", "tap",
                                           "wg", "tailscale", "zt", "lxc", "incus", NULL};
    int i;
    for (i = 0; prefixes[i]; i++) {
        if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0) return 1;
    }
    return 0;
}

static int is_wifi_posix(const char *name) {
    char path[256];
    struct stat st;
    snprintf(path, sizeof path, "/sys/class/net/%s/wireless", name);
    return stat(path, &st) == 0;
}

/* The interface of the default route with the lowest metric, from the
 * kernel's routing table (Linux only; empty elsewhere). */
static void default_iface(char *out, size_t n) {
    char line[512], best[64] = "";
    long best_metric = -1;
    FILE *f = fopen("/proc/net/route", "r");
    out[0] = '\0';
    if (!f) return;
    if (!fgets(line, sizeof line, f)) { /* header line */
        fclose(f);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        char iface[64], dest[16], gw[16];
        unsigned flags;
        int refcnt, use;
        long metric;
        if (sscanf(line, "%63s %15s %15s %x %d %d %ld", iface, dest, gw, &flags, &refcnt, &use, &metric) != 7) continue;
        if (strcmp(dest, "00000000") != 0 || !(flags & 1u)) continue; /* RTF_UP */
        if (best_metric < 0 || metric < best_metric) {
            best_metric = metric;
            copy_str(best, sizeof best, iface);
        }
    }
    fclose(f);
    copy_str(out, n, best);
}

int ds_netif_list(ds_netif *out, int max) {
    struct ifaddrs *list = NULL, *a;
    char def[64];
    int count = 0;

    default_iface(def, sizeof def);
    if (getifaddrs(&list) != 0) return finish(out, 0, max);
    for (a = list; a && count < max; a = a->ifa_next) {
        const struct sockaddr_in *sin;
        ds_netif *f = &out[count];
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_name) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
        sin = (const struct sockaddr_in *)(const void *)a->ifa_addr;
        memset(f, 0, sizeof *f);
        if (!format_ip((const unsigned char *)&sin->sin_addr, f->ip, sizeof f->ip)) continue;
        copy_str(f->name, sizeof f->name, a->ifa_name);
        if (is_virtual_posix(a->ifa_name)) f->kind = DS_NETIF_VIRTUAL;
        else if (is_wifi_posix(a->ifa_name)) f->kind = DS_NETIF_WIFI;
        else if (a->ifa_name[0] == 'e') f->kind = DS_NETIF_ETHERNET; /* eth0, enp3s0, eno1 */
        else f->kind = DS_NETIF_OTHER;
        f->is_default = def[0] && strcmp(def, a->ifa_name) == 0;
        count++;
    }
    freeifaddrs(list);
    return finish(out, count, max);
}

#endif
