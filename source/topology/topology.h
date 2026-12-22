/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TOPOLOGY_H
#define MCF_TOPOLOGY_H

#include <stdint.h>

/* Loads topology files. The format is described in docs/topology_format.md. */
enum {
    MCF_MAX_DEVICES = 256, MCF_MAX_IFACES = 1024, MCF_MAX_LINKS = 512,
    MCF_MAX_RESERVATIONS = 256, MCF_DEVICE_NAME = 41, MCF_IFACE_NAME = 16
};

typedef enum { MCF_ROUTER, MCF_SWITCH, MCF_HOST } mcf_device_type;

typedef struct {
    mcf_device_type type;
    char name[MCF_DEVICE_NAME], label[81];
} mcf_device;

typedef struct {
    int device, link; /* link is -1 if nothing is connected */
    int lan;          /* the same for all interfaces that share a network */
    char name[MCF_IFACE_NAME];
    int wildcard;     /* intX itself, which is never connected */
    /* The rest is for routers. Addresses are in host byte order. */
    int nat, dhcp;
    uint32_t address, mask, first, last;
    uint8_t mac[6];
} mcf_iface;

typedef struct {
    uint64_t delay_us, jitter_us, bandwidth_bps; /* 0 bandwidth is unlimited */
    double loss; /* 0 to 1 */
    int impaired;
} mcf_link_settings;

typedef struct { int a, b; mcf_link_settings settings; } mcf_link;
typedef struct { int router, host_iface, router_iface; uint32_t address; } mcf_reservation;

typedef struct {
    char name[81];
    int device_count, iface_count, link_count, reservation_count;
    mcf_device devices[MCF_MAX_DEVICES];
    mcf_iface ifaces[MCF_MAX_IFACES];
    mcf_link links[MCF_MAX_LINKS];
    mcf_reservation reservations[MCF_MAX_RESERVATIONS];
    char error[320]; /* what is wrong and on which line */
} mcf_topology;

/* Returns 1 on success, or 0 with 'error' set. The structure is large, so
 * allocate it rather than putting it on the stack. */
int mcf_topology_parse(mcf_topology *t, const char *text);
int mcf_topology_load(mcf_topology *t, const char *path);

/* Finds "device.interface", or "device" if it has only one. Returns -1 if none. */
int mcf_topology_find(const mcf_topology *t, const char *name);
int mcf_topology_peer(const mcf_topology *t, int iface); /* -1 if unconnected */
void mcf_format_ip(char out[16], uint32_t ip);

#endif
