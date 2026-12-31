/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FABRIC_H
#define MCF_FABRIC_H

#include <stddef.h>
#include <stdint.h>

#include "network/egress.h"
#include "network/firewall.h"
#include "network/relay.h"
#include "network/routing.h"
#include "network/shaper.h"
#include "network/traffic.h"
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

/* A computer has a link-local IPv6 address, one for each prefix, and often others that change daily. */
enum { MCF_OWN_ADDRESSES = 8 };
typedef struct {
    int has_mac;
    uint8_t mac[6]; /* last seen from this host */
    uint32_t ip;    /* 0 if not seen yet */
    /* The same, but only from ARP. A VM that passes on packets sends other
     * machines' addresses too, but it uses ARP only for its own. */
    uint32_t own_ip;
    uint8_t own_mac[6];
    mcf_ip6 ip6; /* what it answers for by itself, other than link-local ones; or :: */
    mcf_ip6 own6[MCF_OWN_ADDRESSES]; /* all that it uses, the latest first, then :: */
    uint64_t frames_in, frames_out; /* from and to the host */
} mcf_host_status;

/* The answer to one ping or TCP ping, sent by a test host or router. */
typedef enum { MCF_PROBE_NONE, MCF_PROBE_WAITING, MCF_PROBE_REPLY, MCF_PROBE_EXPIRED,
               MCF_PROBE_UNREACHABLE, MCF_PROBE_REFUSED /* only for TCP: that port is closed */ } mcf_probe_state;
typedef struct {
    mcf_probe_state state;
    uint32_t from;   /* who answered */
    int code;        /* for unreachable: the ICMP code, also if it came by IPv6, where the numbers differ */
    int64_t time_ns; /* the round trip */
    int six;         /* it was sent by IPv6, and this answered: */
    mcf_ip6 from6;
} mcf_probe;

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

/* Say this after changing 'down' of a link. The routers find out a while later, as the
 * topology's reroute= says, and then use other ways. */
void mcf_fabric_cut(mcf_fabric *f, int64_t now);
/* Turns a device off or on, but not a host, whose VM has its own power. A cloud takes
 * its regions along. What a device has learned is lost when it is turned off. */
void mcf_fabric_power(mcf_fabric *f, int device, int on, int64_t now);
int mcf_fabric_is_on(const mcf_fabric *f, int device);
int mcf_fabric_switched_on(const mcf_fabric *f, int device); /* the same, but whatever its cloud is */
/* Lets routers know about all changes at once. */
void mcf_fabric_settle(mcf_fabric *f, int64_t now);
/* How often routers changed their ways, and when they last did, or 0. */
int mcf_fabric_rerouted(const mcf_fabric *f, int64_t *when);

/* Pings an address from a test host or router, with a time to live as used by
 * traceroute. With a port other than 0, it begins a TCP connection there instead,
 * and gives it up once that is answered. Replaces the probe before it. */
void mcf_fabric_probe(mcf_fabric *f, int device, uint32_t dest, int ttl, int port, int64_t now);
void mcf_fabric_probe6(mcf_fabric *f, int device, const mcf_ip6 *dest, int ttl, int port, int64_t now);
mcf_probe mcf_fabric_probe_result(const mcf_fabric *f);

mcf_relay *mcf_fabric_relay(mcf_fabric *f); /* the forwarded ports of its test hosts */
mcf_book *mcf_fabric_egress(mcf_fabric *f); /* what its traffic costs */
mcf_firewall *mcf_fabric_firewall(mcf_fabric *f); /* what its routers let through */
/* The traffic of its test hosts. */
mcf_traffic *mcf_fabric_traffic(mcf_fabric *f, int64_t now);
/* Finds the address of a device, interface or region, or reads one. Returns 0 if
 * there is none, or a VM's is not known. */
uint32_t mcf_fabric_address(const mcf_fabric *f, const char *name);
int mcf_fabric_address6(const mcf_fabric *f, const char *name, mcf_ip6 *out); /* the same for IPv6 */

/* What a device learned from passing frames: which MAC address has an IP address
 * (the ARP table of a router or test host), or is behind a port (a switch). */
typedef struct {
    int iface;
    mcf_ip6 ip;  /* or an IPv4 address, as mcf_ip6_from_ip makes it; all 0 on a switch */
    int known;   /* 0 while still waiting for the MAC address */
    uint8_t mac[6];
    int vlan;    /* on a switch that has VLANs, or 0 */
    int64_t age_ms; /* since it was last heard, or asked for */
} mcf_learned;
enum { MCF_MAX_LEARNED = 1024 };
/* Lists that, in the order of interfaces, and returns how many there are. */
int mcf_fabric_learned(const mcf_fabric *f, int device, mcf_learned out[MCF_MAX_LEARNED]);
void mcf_fabric_forget(mcf_fabric *f, int device);
/* As mcf_routing_list, followed by mcf_routing_list6. */
int mcf_fabric_routes(const mcf_fabric *f, int device, mcf_route_entry *out);

/* The routes that were set by hand, which count only with routing=manual. Changing them has
 * an effect at once. Adding one to the same network replaces it. They return what is wrong, or NULL. */
const mcf_manual_routes *mcf_fabric_manual(const mcf_fabric *f);
const char *mcf_fabric_add_route(mcf_fabric *f, const mcf_manual_route *r);
const char *mcf_fabric_remove_route(mcf_fabric *f, const mcf_manual_route *r); /* its next router does not matter */

/* Finds a host's address, its network's mask, and an address there that nobody is
 * known to use: *spare if that is still so. Returns 0 if there is none yet. */
int mcf_fabric_neighborhood(const mcf_fabric *f, int iface, uint32_t *ip, uint32_t *mask,
                            uint32_t *spare);

/* Forgets what was learned about a host whose cable was pulled. */
void mcf_fabric_unplugged(mcf_fabric *f, int iface);
mcf_host_status mcf_fabric_host_status(const mcf_fabric *f, int iface);

#endif
