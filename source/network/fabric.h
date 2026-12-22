/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FABRIC_H
#define MCF_FABRIC_H

#include <stddef.h>
#include <stdint.h>

#include "network/shaper.h"
#include "topology/topology.h"

/*
 * The network described by a topology: its switches and routers, moving real
 * Ethernet frames. It has no sockets, threads or clock of its own. The caller
 * passes in frames and the time in nanoseconds, and receives frames through
 * callbacks.
 */
typedef struct mcf_fabric mcf_fabric;

typedef struct {
    void (*to_host)(void *context, int iface, const uint8_t *frame, size_t length);
    /* A packet for the internet, from a router with NAT. The Ethernet
     * addresses in the frame have no meaning. */
    void (*to_internet)(void *context, int device, const uint8_t *frame, size_t length);
    /* Optional: every frame that leaves or arrives at an interface with
     * capturing switched on. */
    void (*captured)(void *context, int iface, const uint8_t *frame, size_t length, int64_t now);
} mcf_fabric_callbacks;

typedef struct {
    int has_mac;
    uint8_t mac[6]; /* last seen from this host */
    uint32_t ip;    /* 0 if not seen yet */
    uint64_t frames_in, frames_out; /* from and to the host */
} mcf_host_status;

/* The topology must outlive the fabric. internet_dns is where DNS queries
 * sent to a router are passed on to. The seed decides which frames are lost. */
mcf_fabric *mcf_fabric_new(const mcf_topology *t, const mcf_fabric_callbacks *callbacks,
                           void *context, uint32_t internet_dns, uint64_t seed);
void mcf_fabric_free(mcf_fabric *f);

void mcf_fabric_from_host(mcf_fabric *f, int iface, const uint8_t *frame, size_t length,
                          int64_t now);
void mcf_fabric_from_internet(mcf_fabric *f, int device, const uint8_t *frame, size_t length,
                              int64_t now);
/* Call a few times a second, for timeouts. */
void mcf_fabric_tick(mcf_fabric *f, int64_t now);
/* Delivers delayed frames that are due. Call at the time mcf_fabric_next gives. */
void mcf_fabric_run(mcf_fabric *f, int64_t now);
int64_t mcf_fabric_next(const mcf_fabric *f); /* INT64_MAX if nothing is waiting */

/* One direction of a link, or between two regions, given the interface that
 * frames leave from. Settings can be changed while frames are flowing. */
mcf_pipe *mcf_fabric_link(mcf_fabric *f, int from_iface);
mcf_pipe *mcf_fabric_path(mcf_fabric *f, int from_iface, int to_iface);
void mcf_fabric_capture(mcf_fabric *f, int iface, int on);

/* Forgets what was learned about a host whose cable was pulled. */
void mcf_fabric_unplugged(mcf_fabric *f, int iface);
mcf_host_status mcf_fabric_host_status(const mcf_fabric *f, int iface);

#endif
