/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FABRIC_H
#define MCF_FABRIC_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * The network described by a topology: its switches and routers, moving real
 * Ethernet frames. It has no sockets, threads or clock of its own. The caller
 * passes in frames and the time, and receives frames through callbacks.
 */
typedef struct mcf_fabric mcf_fabric;

typedef struct {
    void (*to_host)(void *context, int iface, const uint8_t *frame, size_t length);
    /* A packet for the internet, from a router with NAT. The Ethernet
     * addresses in the frame have no meaning. */
    void (*to_internet)(void *context, int device, const uint8_t *frame, size_t length);
} mcf_fabric_callbacks;

typedef struct {
    int has_mac;
    uint8_t mac[6]; /* last seen from this host */
    uint32_t ip;    /* 0 if not seen yet */
    uint64_t frames_in, frames_out; /* from and to the host */
} mcf_host_status;

/* The topology must outlive the fabric. internet_dns is where DNS queries
 * sent to a router are passed on to. */
mcf_fabric *mcf_fabric_new(const mcf_topology *t, const mcf_fabric_callbacks *callbacks,
                           void *context, uint32_t internet_dns);
void mcf_fabric_free(mcf_fabric *f);

void mcf_fabric_from_host(mcf_fabric *f, int iface, const uint8_t *frame, size_t length,
                          int64_t now_ms);
void mcf_fabric_from_internet(mcf_fabric *f, int device, const uint8_t *frame, size_t length,
                              int64_t now_ms);
/* Call a few times a second, for timeouts. */
void mcf_fabric_tick(mcf_fabric *f, int64_t now_ms);
/* Forgets what was learned about a host whose cable was pulled. */
void mcf_fabric_unplugged(mcf_fabric *f, int iface);
mcf_host_status mcf_fabric_host_status(const mcf_fabric *f, int iface);

#endif
