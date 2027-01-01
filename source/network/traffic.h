/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TRAFFIC_H
#define MCF_TRAFFIC_H

#include <stddef.h>
#include <stdint.h>

#include "network/tcp.h"
#include "topology/topology.h"

/*
 * The traffic that test hosts make and take. A stream sends packets at a steady
 * rate, or with TCP as fast as that finds out, and a listener counts what comes to a port. Nothing is sent or counted
 * until it is started. All sizes are of whole Ethernet frames, as on links, so that
 * a stream of 5 Mbps uses 5 Mbps of a link.
 */
typedef struct mcf_traffic mcf_traffic;

typedef struct {
    /* Sends an IP packet from an interface. Room for the Ethernet header is before it. */
    void (*send)(void *context, int iface, uint8_t *packet, size_t length);
    /* The IPv4 or IPv6 address of a device, interface or address in the network. Returns 0 if there is none. */
    int (*find)(void *context, const char *name, int six, mcf_ip6 *out);
    void *context;
} mcf_traffic_callbacks;

typedef enum { MCF_STREAM_OFF, MCF_STREAM_WAITING, MCF_STREAM_RUNNING, MCF_STREAM_DONE } mcf_flow_state;

typedef struct {
    mcf_flow set;
    mcf_flow_state state;
    const char *note; /* what is wrong, or "" */
    int known;        /* whether what arrives can be counted, as at another test host */
    uint64_t sent, sent_bytes, received, received_bytes, lost;
    uint64_t delay_us;   /* of all that arrived together: one way, or for ICMP there and back */
    int64_t elapsed_ms;  /* that it has been sending */
    /* For TCP, 'lost' are those sent again, and what arrived was acknowledged. */
    uint64_t timeouts;
    mcf_tcp_moment tcp;
    const char *phase;   /* such as "slow start", or "" */
} mcf_flow_status;

typedef struct {
    mcf_listener set;
    int on;
    uint64_t packets, bytes;
    mcf_ip6 from; /* who sent the last one, or :: */
} mcf_listener_status;

/* Begins with the streams and listeners of the topology, which must outlive it. */
mcf_traffic *mcf_traffic_new(const mcf_topology *t, const mcf_traffic_callbacks *callbacks, int64_t now);
void mcf_traffic_free(mcf_traffic *x);

/* These return what is wrong, or NULL. A stream or listener replaces one of the same
 * device with the same name or port; if that is running, it goes on with the new settings. */
const char *mcf_traffic_add_stream(mcf_traffic *x, const mcf_flow *s, int64_t now);
const char *mcf_traffic_add_listener(mcf_traffic *x, const mcf_listener *l);
/* For a listener, the name is like "udp/5001" or "tcp/5001". Without a name, all of the device;
 * and with a device of -1, all there are. */
const char *mcf_traffic_switch(mcf_traffic *x, int device, const char *name, int on, int64_t now);
const char *mcf_traffic_remove(mcf_traffic *x, int device, const char *name);

/* These go through all of them: 'i' counts from 0 until they return 0. */
int mcf_traffic_stream(const mcf_traffic *x, int i, int64_t now, mcf_flow_status *out);
/* The moments of a TCP stream after 'since', as mcf_tcp_past, or -1 if there is no such stream. */
int mcf_traffic_moments(mcf_traffic *x, int device, const char *name, int64_t since, mcf_tcp_moment *out, int most);
int mcf_traffic_listener(const mcf_traffic *x, int i, mcf_listener_status *out);

int64_t mcf_traffic_next(mcf_traffic *x); /* when something is to be sent, or INT64_MAX */
/* The time that counts for what is due first, when it is 'real' now: when it was due, unless
 * that is too long ago to make up for. */
int64_t mcf_traffic_time(mcf_traffic *x, int64_t real);
void mcf_traffic_run(mcf_traffic *x, int64_t at); /* sends what is due first, at that time */
void mcf_traffic_tick(mcf_traffic *x, int64_t now); /* a few times a second */

/* Packets to a test host, of IPv4 or IPv6. 'l4' is where the part after the IP header begins.
 * Returns 1 if it was for a listener or stream. */
int mcf_traffic_hear(mcf_traffic *x, int device, const uint8_t *p, size_t n, size_t l4, int64_t now);
/* An ICMP error about a packet it sent, of which 'quoted' has the IP header and 8 bytes more. Type and code are
 * those of ICMPv6 if that is an IPv6 packet. */
void mcf_traffic_hear_error(mcf_traffic *x, int device, int type, int code, unsigned mtu, const uint8_t *quoted,
                            int64_t now);

#endif
