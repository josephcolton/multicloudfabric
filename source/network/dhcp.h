/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_DHCP_H
#define MCF_DHCP_H

#include <stddef.h>
#include <stdint.h>

/* A DHCP server for one subnet. It handles only DHCP messages; the caller
 * deals with the UDP and IP around them. Addresses are in host byte order. */
enum { MCF_DHCP_LEASES = 512, MCF_DHCP_LEASE_SECONDS = 3600, MCF_DHCP_REPLY = 400 };

typedef struct {
    uint8_t mac[6];
    uint8_t state; /* free, offered, leased or declined */
    uint32_t ip;
    int64_t expires;
} mcf_dhcp_lease;

typedef struct {
    uint32_t server, mask, first, last;
    unsigned mtu; /* to tell clients, or 0 */
    int give_dns; /* offer the server's own address for DNS */
    mcf_dhcp_lease leases[MCF_DHCP_LEASES];
    /* Is this address kept for, or already used by, somebody else? */
    int (*taken)(void *context, uint32_t ip, const uint8_t mac[6]);
    void *context;
} mcf_dhcp;

/* Handles one message. 'reserved' is the address kept for this client, or 0.
 * Returns the reply's length, or 0 for no reply. *to receives the address to
 * send it to, where 0xFFFFFFFF means everybody. */
size_t mcf_dhcp_handle(mcf_dhcp *d, const uint8_t *message, size_t length, uint32_t reserved,
                       int64_t now_ms, uint8_t reply[MCF_DHCP_REPLY], uint32_t *to);

#endif
