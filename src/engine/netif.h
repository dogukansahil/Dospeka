/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The computer's IPv4 addresses, for the join address and the QR code.
 * Windows: GetAdaptersAddresses; POSIX: getifaddrs. Never sends a packet.
 */
#ifndef DS_NETIF_H
#define DS_NETIF_H

enum {
    DS_NETIF_OTHER = 0,
    DS_NETIF_ETHERNET,
    DS_NETIF_WIFI,
    DS_NETIF_VIRTUAL /* VPN, virtual machine and container adapters */
};

typedef struct ds_netif {
    char name[128]; /* UTF-8: "Ethernet", "Wi-Fi", "wlp2s0" ... */
    char ip[48];    /* dotted IPv4 */
    int kind;       /* DS_NETIF_* */
    int is_default; /* carries the default route */
} ds_netif;

/* Fills out with the adapters that are up and have an IPv4 address,
 * leaving out loopback and link-local (169.254.x.x) addresses. The order is
 * the one to offer the user: the default route first, then Ethernet and
 * Wi-Fi, then virtual adapters. Returns the count; when there is no
 * address at all, one entry "Loopback" 127.0.0.1 is returned. */
int ds_netif_list(ds_netif *out, int max);

#endif
