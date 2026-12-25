/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/nat.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#endif
#include <slirp/libslirp.h>

#include "network/packet.h"
#include "platform/system.h"

/* The register_poll_socket callbacks came with version 6 (libslirp 4.9). */
#if SLIRP_CONFIG_VERSION_MAX < 6
typedef int slirp_os_socket;
#endif
/* Older versions do not define slirp_ssize_t. */
#ifdef _WIN32
typedef slirp_ssize_t sent_size;
#else
typedef ssize_t sent_size;
#endif

struct mcf_nat {
    Slirp *slirp;
    int device;
    mcf_nat_deliver deliver;
    void *context;
    uint8_t slirp_mac[6];
    int polled;
    /* Only while a poll list is being built. */
    mcf_pollfd *fds;
    int *count, limit;
};

static const uint8_t our_mac[6] = {0x02, 0x4D, 0x43, 0, 0, 1};

uint32_t mcf_nat_dns(uint32_t network) { return network + 3; }

static void put_arp(uint8_t *f, const uint8_t *to, int operation, uint32_t sender,
                    const uint8_t *target_mac, uint32_t target)
{
    memset(f, 0, 60);
    memcpy(f, to, 6);
    memcpy(f + 6, our_mac, 6);
    mcf_put16(f + 12, MCF_TYPE_ARP);
    memcpy(f + 14, "\0\1\x08\0\6\4", 6);
    mcf_put16(f + 20, (uint32_t)operation);
    memcpy(f + 22, our_mac, 6);
    mcf_put32(f + 28, sender);
    memcpy(f + 32, target_mac, 6);
    mcf_put32(f + 38, target);
}

/* A frame from libslirp. It asks by ARP who owns each guest address, and we
 * answer for all of them; the router knows where they really are. */
static sent_size from_slirp(const void *data, size_t length, void *opaque)
{
    mcf_nat *n = opaque;
    const uint8_t *f = data;
    uint8_t reply[60];
    if (length >= 42 && mcf_get16(f + 12) == MCF_TYPE_ARP) {
        if (mcf_get16(f + 20) == 1) {
            put_arp(reply, f + 6, 2, mcf_get32(f + 38), f + 22, mcf_get32(f + 28));
            slirp_input(n->slirp, reply, sizeof reply);
        } else {
            memcpy(n->slirp_mac, f + 22, 6);
        }
    } else if (length >= MCF_ETH + MCF_IP_HEADER) {
        n->deliver(n->context, n->device, f, length);
    }
    return (sent_size)length;
}

static int64_t clock_ns(void *opaque) { (void)opaque; return mcf_clock_ms() * 1000000; }
static void guest_error(const char *message, void *opaque) { (void)message; (void)opaque; }
/* libslirp uses timers only for IPv6, which is off. */
static void *timer_new(SlirpTimerId id, void *c, void *o) { (void)id; (void)c; (void)o; return calloc(1, 1); }
static void timer_free(void *timer, void *o) { (void)o; free(timer); }
static void timer_mod(void *timer, int64_t when, void *o) { (void)timer; (void)when; (void)o; }
static void note_socket(slirp_os_socket s, void *o) { (void)s; (void)o; }
static void notify(void *o) { (void)o; }

/* 'self' is libslirp's own address, and 'guest' is any other. */
static mcf_nat *start(uint32_t network, uint32_t mask, uint32_t self, uint32_t dns, uint32_t guest,
                      int device, mcf_nat_deliver deliver, void *context)
{
    static const SlirpCb callbacks = {
        .send_packet = from_slirp, .guest_error = guest_error, .clock_get_ns = clock_ns,
        .timer_new_opaque = timer_new, .timer_free = timer_free, .timer_mod = timer_mod,
        .notify = notify,
#if SLIRP_CONFIG_VERSION_MAX >= 6
        .register_poll_socket = note_socket, .unregister_poll_socket = note_socket,
#else
        .register_poll_fd = note_socket, .unregister_poll_fd = note_socket,
#endif
    };
    static const uint8_t zero[6], everyone[6] = {255, 255, 255, 255, 255, 255};
    uint8_t arp[60];
    SlirpConfig config;
    mcf_nat *n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    memset(&config, 0, sizeof config);
    config.version = SLIRP_CONFIG_VERSION_MAX >= 6 ? 6 : 4;
    config.in_enabled = true;
    config.vnetwork.s_addr = htonl(network);
    config.vnetmask.s_addr = htonl(mask);
    config.vhost.s_addr = htonl(self);
    config.vdhcp_start.s_addr = htonl(guest);
    config.vnameserver.s_addr = htonl(dns);
    config.disable_host_loopback = true;
    config.disable_dhcp = true;
    n->device = device;
    n->deliver = deliver;
    n->context = context;
    n->slirp = slirp_new(&config, &callbacks, n);
    if (!n->slirp) {
        free(n);
        return NULL;
    }
    put_arp(arp, everyone, 1, guest, zero, self);
    slirp_input(n->slirp, arp, sizeof arp); /* learn libslirp's MAC address */
    return n;
}

mcf_nat *mcf_nat_new(uint32_t network, int device, mcf_nat_deliver deliver, void *context)
{
    return start(network, 0xFFFFFF00u, network + 2, mcf_nat_dns(network), network + 15, device,
                 deliver, context);
}

mcf_nat *mcf_nat_door(uint32_t guest, uint32_t self, uint32_t mask, mcf_nat_deliver deliver,
                      void *context)
{
    return start(self & mask, mask, self, self, guest, 0, deliver, context);
}

int mcf_nat_open_port(mcf_nat *n, int port, uint32_t guest)
{
    struct in_addr here = {.s_addr = htonl(0x7F000001)}, there = {.s_addr = htonl(guest)};
    return slirp_add_hostfwd(n->slirp, 0, here, port, there, 22) == 0;
}

void mcf_nat_free(mcf_nat *n)
{
    if (n) {
        slirp_cleanup(n->slirp);
        free(n);
    }
}

void mcf_nat_send(mcf_nat *n, const uint8_t *frame, size_t length)
{
    uint8_t f[MCF_ETH_MAX];
    if (length < MCF_ETH || length > sizeof f)
        return;
    memcpy(f, n->slirp_mac, 6);
    memcpy(f + 6, our_mac, 6);
    memcpy(f + 12, frame + 12, length - 12);
    slirp_input(n->slirp, f, (int)length);
}

static int add_poll(slirp_os_socket s, int events, void *opaque)
{
    mcf_nat *n = opaque;
    if (*n->count == n->limit)
        return -1;
    mcf_pollfd *fd = &n->fds[*n->count];
    fd->fd = s;
    fd->events = (short)((events & SLIRP_POLL_IN ? POLLIN : 0) |
                         (events & SLIRP_POLL_OUT ? POLLOUT : 0));
    fd->revents = 0;
    return (*n->count)++;
}

void mcf_nat_before_poll(mcf_nat *n, mcf_pollfd *fds, int *count, int limit, int *timeout_ms)
{
    uint32_t timeout = (uint32_t)*timeout_ms;
    n->fds = fds;
    n->count = count;
    n->limit = limit;
#if SLIRP_CONFIG_VERSION_MAX >= 6
    slirp_pollfds_fill_socket(n->slirp, &timeout, add_poll, n);
#else
    slirp_pollfds_fill(n->slirp, &timeout, add_poll, n);
#endif
    if ((int)timeout < *timeout_ms)
        *timeout_ms = (int)timeout;
}

static int get_revents(int index, void *opaque)
{
    mcf_nat *n = opaque;
    int r = index < 0 ? 0 : n->fds[index].revents;
    return (r & POLLIN ? SLIRP_POLL_IN : 0) | (r & POLLOUT ? SLIRP_POLL_OUT : 0) |
           (r & POLLERR ? SLIRP_POLL_ERR : 0) | (r & POLLHUP ? SLIRP_POLL_HUP : 0);
}

void mcf_nat_after_poll(mcf_nat *n, const mcf_pollfd *fds, int failed)
{
    (void)fds; /* the same list as before the poll */
    slirp_pollfds_poll(n->slirp, failed, get_revents, n);
}
