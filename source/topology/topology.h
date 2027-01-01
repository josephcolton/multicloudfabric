/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TOPOLOGY_H
#define MCF_TOPOLOGY_H

#include <stddef.h>
#include <stdint.h>

#include "common/ip6.h"

/* Loads topology files. The format is described in docs/topology_format.md. */
enum {
    MCF_MAX_DEVICES = 256, MCF_MAX_IFACES = 2048, MCF_MAX_LINKS = 1024,
    MCF_MAX_REGIONS = 128, MCF_MAX_METRICS = 8, MCF_MAX_PRICES = 16,
    MCF_LOWEST_MTU = 576, MCF_MTU = 1500 /* the default, and the internet's */, MCF_HIGHEST_MTU = 9000,
    MCF_IP6_MTU = 1280 /* the least that IPv6 needs */, MCF_RULE_ADDRESSES = 64 /* that the name of a device can mean */,
    MCF_REROUTE_MS = 1000 /* the default */, MCF_MOST_REROUTE_MS = 600000,
    MCF_MAX_RESERVATIONS = 256, MCF_MAX_STREAMS = 256, MCF_MAX_LISTENERS = 256, MCF_MAX_FORWARDS = 256, MCF_MAX_EGRESS = 1024, MCF_MAX_EVENTS = 256, MCF_MAX_ROUTES = 1024, MCF_MAX_RULES = 512,
    MCF_MAX_VLANS = 64 /* different ones in a network */, MCF_LAST_VLAN = 4094,
    MCF_LOWEST_SIZE = 64, MCF_LOWEST_SIZE6 = MCF_LOWEST_SIZE + 20 /* as its header is larger */, MCF_TRAFFIC_PORT = 5001 /* unless another is given */, MCF_DEVICE_NAME = 41, MCF_IFACE_NAME = 16
};

/* A backbone is a router with one interface per region. Each region is a switch
 * whose "gateway" port is linked to that interface. */
typedef enum { MCF_ROUTER, MCF_SWITCH, MCF_HOST, MCF_BACKBONE, MCF_REGION, MCF_TEST } mcf_device_type;

typedef struct {
    mcf_device_type type;
    char name[MCF_DEVICE_NAME], label[81];
    int placed, x, y; /* where its middle is drawn, if the file says */
} mcf_device;

typedef struct {
    int device, link; /* link is -1 if nothing is connected */
    int lan;          /* the same for all interfaces that share a network */
    char name[MCF_IFACE_NAME];
    int wildcard;     /* intX itself, which is never connected */
    /* The rest is for routers, backbones and test hosts. Addresses are in host byte order. */
    int nat, dhcp;
    uint32_t address, mask, first, last;
    mcf_ip6 address6; /* of a router, backbone or test host, beside the other one */
    int bits6;        /* of its prefix, or 0 if it has none */
    uint8_t mac[6];
    uint32_t gateway; /* of a test host, or 0 */
    mcf_ip6 gateway6; /* the same, or :: */
    int region; /* on a backbone: which row and column of 'paths' it uses */
    /* Of a router: this one is a VLAN of its interface 'parent', and uses the cable there. Its
     * link is that of the parent, or -1 if that does not carry the VLAN. 0 for all others. */
    int vlan, parent;
} mcf_iface;

typedef struct {
    uint64_t delay_us, jitter_us, bandwidth_bps; /* 0 bandwidth is unlimited */
    uint64_t queue_us; /* longest wait for the rate limit; 0 is the default */
    double loss; /* 0 to 1 */
    unsigned mtu; /* the largest IP packet, in bytes; 0 is the default */
    int impaired;
} mcf_link_settings;

/* What a link carries besides one VLAN: those in a list, or all. Frames are tagged then, except those of VLAN 1. */
typedef enum { MCF_ACCESS, MCF_TRUNK_SOME, MCF_TRUNK_ALL } mcf_trunk;
typedef struct {
    int a, b;
    mcf_link_settings settings;
    mcf_trunk trunk;
    int vlan;         /* the only one, without a trunk; 0 if the file does not say, which is VLAN 1 */
    uint64_t carried; /* with a list: a bit for each one of mcf_topology.vlans */
} mcf_link;
/* One direction between two regions. */
typedef struct {
    mcf_link_settings settings;
    int has_delay, has_bandwidth, has_price;
    double price; /* for each 10^9 bytes that leave this way */
} mcf_region_path;
typedef struct { int router, host_iface, router_iface; uint32_t address; } mcf_reservation;

typedef enum { MCF_FLOW_UDP, MCF_FLOW_ICMP, MCF_FLOW_TCP, MCF_FLOW_TYPES } mcf_flow_type;
typedef enum { MCF_CUBIC, MCF_RENO, MCF_TAHOE, MCF_TCP_KINDS } mcf_tcp_kind; /* how TCP avoids congestion */
extern const char *const mcf_flow_names[MCF_FLOW_TYPES], *const mcf_tcp_names[MCF_TCP_KINDS]; /* as in files */

/* Packets that a test host sends, and a port where it counts them. */
typedef struct {
    int device;
    char name[24], to[MCF_DEVICE_NAME + MCF_IFACE_NAME]; /* a device, interface or address */
    mcf_flow_type type;
    mcf_tcp_kind tcp;
    int six;                  /* it uses the IPv6 address of the destination */
    unsigned port, from_port; /* 0: chosen by itself */
    unsigned size;            /* of its IP packets; 0: as large as fits */
    uint64_t rate_bps;        /* 0, for TCP: as fast as it can */
    uint64_t total;           /* bytes to send, or 0 to go on until it is stopped */
    int at_start;             /* whether it starts together with the network */
} mcf_flow;
typedef struct { int device, tcp; unsigned port; int at_start; } mcf_listener;

/* A port of a test host whose traffic goes on to a port of another device, over IPv4 or IPv6 as it came. */
typedef struct { int device, tcp; unsigned port, to_port; char to[MCF_DEVICE_NAME + MCF_IFACE_NAME]; } mcf_forward;

/* What traffic that leaves at an interface costs, if it goes to some destination. */
typedef struct {
    int iface;
    char to[MCF_DEVICE_NAME + MCF_IFACE_NAME]; /* a device, interface, address or subnet of either kind, or "default" */
    double price; /* for 10^9 bytes */
} mcf_egress;

/* Something to do a while after the schedule was started. */
typedef struct {
    int64_t at_ms;
    char what[200]; /* its words, such as "link|r1.int2|down" */
} mcf_event;

/* What routers look for in a way: few hops, little delay, or much bandwidth. Or they
 * know only the ways that somebody has set. */
typedef enum { MCF_BY_HOPS, MCF_BY_LATENCY, MCF_BY_THROUGHPUT, MCF_MANUAL, MCF_ROUTINGS } mcf_routing_mode;
extern const char *const mcf_routing_names[MCF_ROUTINGS]; /* as in routing= */

/* A way that somebody has set at a router. */
typedef struct {
    int device;
    uint32_t network, mask; /* both 0: everything else */
    uint32_t via;           /* the next router, on one of this one's networks */
    int six;                /* it is for IPv6, and these count instead */
    mcf_ip6 network6, via6;
    int bits6;              /* 0: everything else */
} mcf_manual_route;
typedef struct { int count; mcf_manual_route list[MCF_MAX_ROUTES]; } mcf_manual_routes;

/* What a router's firewall does with packets, by where they come from, where they go, and their
 * protocol and port. Rejecting is blocking, and telling the sender. */
typedef enum { MCF_ALLOW, MCF_BLOCK, MCF_REJECT, MCF_VERDICTS } mcf_verdict;
extern const char *const mcf_verdict_names[MCF_VERDICTS]; /* as in files */
typedef struct {
    int router;
    mcf_verdict verdict;
    char from[MCF_DEVICE_NAME + MCF_IFACE_NAME], to[MCF_DEVICE_NAME + MCF_IFACE_NAME]; /* a device, interface, address or subnet of either kind, "internet" or "any" */
    int protocol;         /* its number, or 0 for all */
    unsigned first, last; /* the ports it goes to, or 0 for all */
} mcf_rule;
typedef struct {
    int count;
    mcf_rule list[MCF_MAX_RULES]; /* the first that fits counts */
    mcf_verdict otherwise[MCF_MAX_DEVICES];
} mcf_rules;

typedef struct {
    char name[81];
    mcf_routing_mode routing;
    mcf_manual_routes routes; /* used only with MCF_MANUAL */
    mcf_rules rules;
    unsigned mtu; /* of links and paths that do not say */
    int reroute_ms; /* how long routers take to notice a failure, or -1 if they never do */
    int device_count, iface_count, link_count, reservation_count, region_count, metrics_count, prices_count;
    int stream_count, listener_count, forward_count, egress_count, event_count;
    int events_at_start; /* whether the schedule starts together with the network */
    char currency[8]; /* of egress costs, such as "USD" */
    mcf_device devices[MCF_MAX_DEVICES];
    mcf_iface ifaces[MCF_MAX_IFACES];
    mcf_link links[MCF_MAX_LINKS];
    mcf_reservation reservations[MCF_MAX_RESERVATIONS];
    mcf_flow streams[MCF_MAX_STREAMS];
    mcf_listener listeners[MCF_MAX_LISTENERS];
    mcf_forward forwards[MCF_MAX_FORWARDS];
    mcf_egress egress[MCF_MAX_EGRESS]; /* the first that fits counts */
    mcf_event events[MCF_MAX_EVENTS]; /* in the order of the file */
    int vlan_count, vlans[MCF_MAX_VLANS]; /* the numbers of all that the file names. The first is 1. */
    uint8_t has_vlans[MCF_MAX_DEVICES];   /* a switch that keeps them apart; others pass on every frame as it is */
    int16_t lans[MCF_MAX_DEVICES][MCF_MAX_VLANS]; /* of a switch: mcf_iface.lan for each VLAN, or -1 */
    /* [from][to]. From a region to itself is what its hosts send each other. */
    mcf_region_path paths[MCF_MAX_REGIONS][MCF_MAX_REGIONS];
    mcf_region_path internet[MCF_MAX_REGIONS]; /* only the price counts */
    char metrics[MCF_MAX_METRICS][1024]; /* metrics files, in file order */
    char prices[MCF_MAX_PRICES][1024];   /* egress files, the same */
    char error[1400]; /* what is wrong and on which line */
} mcf_topology;

/* Returns 1 on success, or 0 with 'error' set. The structure is large, so
 * allocate it rather than putting it on the stack. */
int mcf_topology_parse(mcf_topology *t, const char *text);
int mcf_topology_load(mcf_topology *t, const char *path);

/* Finds "device.interface", or "device" if it has only one. Returns -1 if none. */
int mcf_topology_find(const mcf_topology *t, const char *name);
int mcf_topology_peer(const mcf_topology *t, int iface); /* -1 if unconnected */
int mcf_link_carries(const mcf_topology *t, int link, int vlan);
int mcf_link_in_lan(const mcf_topology *t, int link, int lan); /* whether frames of this LAN use it */
/* A router's interface for frames of a VLAN that come in there, tagged unless it is 1. -1 if there is none. */
int mcf_vlan_iface(const mcf_topology *t, int iface, int vlan);
/* Reads a link's "vlan=10", "trunk=all" or "trunk=10,20". Returns what is wrong, or NULL. 't' gets the numbers. */
const char *mcf_vlan_read(mcf_topology *t, mcf_link *link, const char *setting);
int mcf_is_vlan_setting(const char *setting);
void mcf_vlan_format(char *out, size_t size, const mcf_topology *t, const mcf_link *link); /* the same text, or "" */
/* The backbone interface for a region's name, or -1. */
int mcf_topology_region(const mcf_topology *t, const char *name);
/* Applies one setting, such as "delay=5ms". Returns 0 if it is not valid. */
int mcf_settings_apply(mcf_link_settings *s, const char *setting);
void mcf_settings_format(char *out, size_t size, const mcf_link_settings *s);
unsigned mcf_settings_mtu(const mcf_link_settings *s);
/* Reads a stream from fields such as "web", "sink", "udp", "rate=5mbps", in that order.
 * Returns what is wrong, or NULL. Whether there is such a destination is not checked. */
const char *mcf_flow_read(mcf_flow *s, char **field, int count);
/* Why it cannot send there, or NULL. The address of a VM may still be unknown. */
const char *mcf_flow_problem(const mcf_topology *t, const mcf_flow *s);
/* Its settings, such as "udp rate=5mbps port=5001". */
void mcf_flow_format(char *out, size_t size, const mcf_flow *s);
/* The same for fields such as "tcp", "8080", "server", "80". */
const char *mcf_forward_read(mcf_forward *w, char **field, int count);
const char *mcf_forward_problem(const mcf_topology *t, const mcf_forward *w); /* as mcf_flow_problem */
/* The price from a region to another, itself or "internet", or NULL if there is none like that. */
mcf_region_path *mcf_region_price(mcf_topology *t, const char *from, const char *to);
/* Reads an egress cost from fields such as "client.int1", "server", "0.09". Returns what is wrong, or NULL. */
const char *mcf_egress_read(const mcf_topology *t, mcf_egress *e, char **field, int count);
/* Reads an event from fields such as "10s", "link", "r1.int2", "down". Returns what is wrong, or NULL. */
const char *mcf_event_read(const mcf_topology *t, mcf_event *e, char **field, int count);
void mcf_event_time(char out[24], int64_t at_ms); /* such as "2.5s" */
/* Reads a way from a router to a network from fields such as "10.0.2.0/24" or "default", and
 * "10.0.12.2". Returns what is wrong, or NULL. */
const char *mcf_route_read(const mcf_topology *t, mcf_manual_route *r, int router, char **field, int count);
/* Reads only the network. "default" is for IPv4, and "::/0" the same for IPv6. Returns 0 if it is none. */
int mcf_route_read_network(const char *s, mcf_manual_route *r);
void mcf_route_format(char to[MCF_IP6_TEXT + 4], char via[MCF_IP6_TEXT], const mcf_manual_route *r); /* the same fields */
int mcf_route_same(const mcf_manual_route *a, const mcf_manual_route *b); /* whether both are of one router, to one network */
/* Reads a rule from fields such as "allow", "any", "server", "tcp/80". Returns what is wrong, or NULL. */
const char *mcf_rule_read(const mcf_topology *t, mcf_rule *r, int router, char **field, int count);
void mcf_rule_service(char out[24], const mcf_rule *r); /* its last field */
int mcf_read_verdict(const char *s, mcf_verdict *out); /* 0 if it is none */
/* The interface of a device on whose network an address is, or -1. */
int mcf_topology_toward(const mcf_topology *t, int device, uint32_t ip);
int mcf_topology_toward6(const mcf_topology *t, int device, const mcf_ip6 *ip);
void mcf_format_subnet(char out[24], uint32_t network, uint32_t mask); /* such as "10.0.2.0/24", or "default" */
int mcf_price_read(const char *s, double *price); /* such as "0.09" */
int mcf_read_subnet(const char *s, uint32_t *network, uint32_t *mask); /* such as "10.0.0.0/8", or one address */
int mcf_read_subnet6(const char *s, mcf_ip6 *network, int *bits); /* such as "fd00:1::/64", or one address */
/* The same for fields such as "udp", "5001". */
const char *mcf_listener_read(mcf_listener *l, char **field, int count);
int mcf_is_router(const mcf_topology *t, int device); /* a router or backbone */
int mcf_is_switch(const mcf_topology *t, int device); /* a switch or region */
void mcf_format_ip(char out[16], uint32_t ip);

#endif
