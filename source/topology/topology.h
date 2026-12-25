/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TOPOLOGY_H
#define MCF_TOPOLOGY_H

#include <stddef.h>
#include <stdint.h>

/* Loads topology files. The format is described in docs/topology_format.md. */
enum {
    MCF_MAX_DEVICES = 256, MCF_MAX_IFACES = 2048, MCF_MAX_LINKS = 1024,
    MCF_MAX_REGIONS = 128, MCF_MAX_METRICS = 8,
    MCF_LOWEST_MTU = 576, MCF_MTU = 1500 /* the default, and the internet's */, MCF_HIGHEST_MTU = 9000,
    MCF_MAX_RESERVATIONS = 256, MCF_DEVICE_NAME = 41, MCF_IFACE_NAME = 16
};

/* A backbone is a router with one interface per region. Each region is a switch
 * whose "gateway" port is linked to that interface. */
typedef enum { MCF_ROUTER, MCF_SWITCH, MCF_HOST, MCF_BACKBONE, MCF_REGION, MCF_ECHO } mcf_device_type;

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
    /* The rest is for routers, backbones and echo hosts. Addresses are in host byte order. */
    int nat, dhcp;
    uint32_t address, mask, first, last;
    uint8_t mac[6];
    uint32_t gateway; /* of an echo host, or 0 */
    int region; /* on a backbone: which row and column of 'paths' it uses */
} mcf_iface;

typedef struct {
    uint64_t delay_us, jitter_us, bandwidth_bps; /* 0 bandwidth is unlimited */
    uint64_t queue_us; /* longest wait for the rate limit; 0 is the default */
    double loss; /* 0 to 1 */
    unsigned mtu; /* the largest IP packet, in bytes; 0 is the default */
    int impaired;
} mcf_link_settings;

typedef struct { int a, b; mcf_link_settings settings; } mcf_link;
/* One direction between two regions. */
typedef struct { mcf_link_settings settings; int has_delay, has_bandwidth; } mcf_region_path;
typedef struct { int router, host_iface, router_iface; uint32_t address; } mcf_reservation;

/* What routers look for in a way: few hops, little delay, or much bandwidth. */
typedef enum { MCF_BY_HOPS, MCF_BY_LATENCY, MCF_BY_THROUGHPUT, MCF_ROUTINGS } mcf_routing_mode;
extern const char *const mcf_routing_names[MCF_ROUTINGS]; /* as in routing= */

typedef struct {
    char name[81];
    mcf_routing_mode routing;
    unsigned mtu; /* of links and paths that do not say */
    int device_count, iface_count, link_count, reservation_count, region_count, metrics_count;
    mcf_device devices[MCF_MAX_DEVICES];
    mcf_iface ifaces[MCF_MAX_IFACES];
    mcf_link links[MCF_MAX_LINKS];
    mcf_reservation reservations[MCF_MAX_RESERVATIONS];
    mcf_region_path paths[MCF_MAX_REGIONS][MCF_MAX_REGIONS]; /* [from][to] */
    char metrics[MCF_MAX_METRICS][1024]; /* metrics files, in file order */
    char error[1400]; /* what is wrong and on which line */
} mcf_topology;

/* Returns 1 on success, or 0 with 'error' set. The structure is large, so
 * allocate it rather than putting it on the stack. */
int mcf_topology_parse(mcf_topology *t, const char *text);
int mcf_topology_load(mcf_topology *t, const char *path);

/* Finds "device.interface", or "device" if it has only one. Returns -1 if none. */
int mcf_topology_find(const mcf_topology *t, const char *name);
int mcf_topology_peer(const mcf_topology *t, int iface); /* -1 if unconnected */
/* The backbone interface for a region's name, or -1. */
int mcf_topology_region(const mcf_topology *t, const char *name);
/* Applies one setting, such as "delay=5ms". Returns 0 if it is not valid. */
int mcf_settings_apply(mcf_link_settings *s, const char *setting);
void mcf_settings_format(char *out, size_t size, const mcf_link_settings *s);
unsigned mcf_settings_mtu(const mcf_link_settings *s);
int mcf_is_router(const mcf_topology *t, int device); /* a router or backbone */
int mcf_is_switch(const mcf_topology *t, int device); /* a switch or region */
void mcf_format_ip(char out[16], uint32_t ip);

#endif
