/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Experiment, not product code: can libslirp give several routed subnets
 * internet access? Acts as a router with one VM port per subnet:
 *
 *   vm-a 10.1.0.10 -- [10.1.0.1  router  10.2.0.1] -- vm-b 10.2.0.10
 *                               |
 *                        libslirp 10.0.2.0/24 -- host's internet connection
 *
 * Guest addresses reach libslirp unchanged. libslirp asks by ARP who owns
 * each one, and the router answers for all of them.
 */
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "network/transport/frame_stream.h"
#include "platform/net.h"
#include <slirp/libslirp.h>
#ifndef _WIN32
#include <arpa/inet.h>
#endif

enum { LANS = 2, MAX_FDS = 600 };
#define IP(a, b, c, d) \
    ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

typedef struct {
    mcf_socket listener, peer;
    mcf_stream in, out;
    uint8_t vm_mac[6];
    int mac_known;
    uint64_t to_nat, from_nat, to_lan, blocked, dropped;
} lan;

static lan lans[LANS];
static Slirp *slirp;
static const uint8_t router_mac[6] = {0x02, 0x4D, 0x43, 0, 0, 1};
static uint8_t slirp_mac[6];
static int slirp_mac_known;
static uint64_t arp_from_nat, nat_unroutable;
static mcf_pollfd fds[MAX_FDS];
static int fd_count;
static volatile sig_atomic_t stopping;
static void on_signal(int n) { (void)n; stopping = 1; }

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return IP(p[0], p[1], p[2], p[3]); }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF); }

static int lan_of(uint32_t ip)
{
    for (int i = 0; i < LANS; i++)
        if (ip >> 8 == IP(10, 1 + i, 0, 0) >> 8)
            return i;
    return -1;
}

static void to_vm(int i, const uint8_t *f, size_t n)
{
    if (lans[i].peer == MCF_NO_SOCKET || !mcf_stream_put_frame(&lans[i].out, f, n))
        lans[i].dropped++;
}

/* Turns an ARP request into a reply saying the router owns the address. */
static size_t arp_reply(const uint8_t *f, uint8_t *r)
{
    memset(r, 0, 60);
    memcpy(r, f + 6, 6);
    memcpy(r + 6, router_mac, 6);
    memcpy(r + 12, f + 12, 8);
    put16(r + 20, 2);
    memcpy(r + 22, router_mac, 6);
    memcpy(r + 28, f + 38, 4);
    memcpy(r + 32, f + 22, 10);
    return 60;
}

static int is_arp_request(const uint8_t *f, size_t n)
{
    return n >= 42 && get16(f + 12) == 0x0806 && get16(f + 20) == 1;
}

/* Checks the IPv4 header, then does what every router hop must. */
static int route_hop(uint8_t *f, size_t n)
{
    if (n < 34 || get16(f + 12) != 0x0800 || f[14] >> 4 != 4)
        return 0;
    size_t header = (size_t)(f[14] & 15) * 4;
    if (header < 20 || n < 14 + header || f[22] <= 1)
        return 0;
    f[22]--;
    put16(f + 24, 0);
    uint32_t sum = 0;
    for (size_t i = 0; i < header; i += 2)
        sum += get16(f + 14 + i);
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    put16(f + 24, ~sum & 0xFFFF);
    return 1;
}

static int is_private(uint32_t ip)
{
    return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 24 == 0 || ip >> 24 >= 224 ||
           ip >> 20 == IP(172, 16, 0, 0) >> 20 || ip >> 16 == IP(192, 168, 0, 0) >> 16 ||
           ip >> 16 == IP(169, 254, 0, 0) >> 16 || ip >> 22 == IP(100, 64, 0, 0) >> 22;
}

/* libslirp has a frame for the guests. */
static slirp_ssize_t from_slirp(const void *data, size_t n, void *opaque)
{
    (void)opaque;
    uint8_t f[MCF_FRAME_MAX] = {0};
    if (n < 14 || n > sizeof f)
        return (slirp_ssize_t)n;
    memcpy(f, data, n);
    if (is_arp_request(f, n)) {
        uint8_t r[60];
        arp_from_nat++;
        slirp_input(slirp, r, (int)arp_reply(f, r));
    } else if (get16(f + 12) == 0x0806) {
        memcpy(slirp_mac, f + 22, 6);
        slirp_mac_known = 1;
    } else if (n >= 34) {
        int i = lan_of(get32(f + 30));
        if (i >= 0 && lans[i].mac_known && route_hop(f, n)) {
            memcpy(f, lans[i].vm_mac, 6);
            memcpy(f + 6, router_mac, 6);
            lans[i].from_nat++;
            to_vm(i, f, n);
        } else {
            nat_unroutable++;
        }
    }
    return (slirp_ssize_t)n;
}

static void ask_slirp_mac(void)
{
    uint8_t f[60] = {0};
    memset(f, 0xFF, 6);
    memcpy(f + 6, router_mac, 6);
    put16(f + 12, 0x0806);
    put16(f + 14, 1);
    put16(f + 16, 0x0800);
    f[18] = 6;
    f[19] = 4;
    put16(f + 20, 1);
    memcpy(f + 22, router_mac, 6);
    put32(f + 28, IP(10, 0, 2, 15));
    put32(f + 38, IP(10, 0, 2, 2));
    slirp_input(slirp, f, sizeof f);
}

static void from_vm(int i, const uint8_t *data, size_t n)
{
    uint8_t f[MCF_FRAME_MAX], r[60];
    memcpy(f, data, n);
    memcpy(lans[i].vm_mac, f + 6, 6);
    lans[i].mac_known = 1;
    if (is_arp_request(f, n)) {
        if (get32(f + 38) == IP(10, 1 + i, 0, 1))
            to_vm(i, r, arp_reply(f, r));
        return;
    }
    if (memcmp(f, router_mac, 6) != 0 || n < 34 || lan_of(get32(f + 26)) != i ||
        !route_hop(f, n))
        return;
    memcpy(f + 6, router_mac, 6);
    uint32_t to = get32(f + 30);
    int j = lan_of(to);
    if (j >= 0) {
        if (lans[j].mac_known) {
            memcpy(f, lans[j].vm_mac, 6);
            lans[i].to_lan++;
            to_vm(j, f, n);
        }
    } else if (is_private(to) && to != IP(10, 0, 2, 3)) {
        lans[i].blocked++; /* only the DNS forwarder is allowed */
    } else if (slirp_mac_known) {
        memcpy(f, slirp_mac, 6);
        lans[i].to_nat++;
        slirp_input(slirp, f, (int)n);
    }
}

static int64_t now_ns(void *opaque)
{
    (void)opaque;
#ifdef _WIN32
    LARGE_INTEGER c, hz;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&hz);
    return c.QuadPart / hz.QuadPart * 1000000000 +
           c.QuadPart % hz.QuadPart * 1000000000 / hz.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
}

static void guest_error(const char *m, void *o) { (void)o; fprintf(stderr, "slirp: %s\n", m); }
/* libslirp only uses timers for IPv6, which is off. */
static void *timer_new(SlirpTimerId id, void *c, void *o) { (void)id; (void)c; (void)o; return calloc(1, 1); }
static void timer_free(void *t, void *o) { (void)o; free(t); }
static void timer_mod(void *t, int64_t when, void *o) { (void)t; (void)when; (void)o; }
static void socket_note(slirp_os_socket s, void *o) { (void)s; (void)o; }
static void notify(void *o) { (void)o; }

static int add_poll(slirp_os_socket s, int events, void *o)
{
    (void)o;
    if (fd_count == MAX_FDS)
        return -1;
    fds[fd_count].fd = s;
    fds[fd_count].events = (short)((events & SLIRP_POLL_IN ? POLLIN : 0) |
                                   (events & SLIRP_POLL_OUT ? POLLOUT : 0));
    fds[fd_count].revents = 0;
    return fd_count++;
}

static int get_revents(int i, void *o)
{
    (void)o;
    int r = i < 0 ? 0 : fds[i].revents;
    return (r & POLLIN ? SLIRP_POLL_IN : 0) | (r & POLLOUT ? SLIRP_POLL_OUT : 0) |
           (r & POLLERR ? SLIRP_POLL_ERR : 0) | (r & POLLHUP ? SLIRP_POLL_HUP : 0);
}

static void unplug(lan *l)
{
    mcf_net_close(l->peer);
    l->peer = MCF_NO_SOCKET;
    mcf_stream_reset(&l->in);
    mcf_stream_reset(&l->out);
}

static void receive(int i)
{
    lan *l = &lans[i];
    size_t room, n;
    const uint8_t *f;
    uint8_t *space = mcf_stream_space(&l->in, &room);
    int got = mcf_net_receive(l->peer, space, room);
    if (got > 0)
        mcf_stream_commit(&l->in, (size_t)got);
    mcf_frame_result r = MCF_FRAME_PARTIAL;
    while (got > 0 && (r = mcf_stream_peek_frame(&l->in, &f, &n)) == MCF_FRAME_READY) {
        from_vm(i, f, n);
        mcf_stream_consume(&l->in, MCF_FRAME_HEADER + n);
    }
    if (got == MCF_IO_CLOSED || r == MCF_FRAME_INVALID)
        unplug(l);
}

static void transmit(lan *l)
{
    while (l->peer != MCF_NO_SOCKET && mcf_stream_queued(&l->out) > 0) {
        int n = mcf_net_send(l->peer, mcf_stream_head(&l->out), mcf_stream_queued(&l->out));
        if (n > 0)
            mcf_stream_consume(&l->out, (size_t)n);
        else if (n == MCF_IO_CLOSED)
            unplug(l);
        else
            return;
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#ifdef SIGBREAK
    signal(SIGBREAK, on_signal);
#endif
    if (!mcf_net_start())
        return 1;
    printf("ports");
    for (int i = 0; i < LANS; i++) {
        uint16_t port = 0;
        lans[i].peer = MCF_NO_SOCKET;
        lans[i].listener = mcf_net_listen(&port);
        if (lans[i].listener == MCF_NO_SOCKET)
            return 1;
        printf(" %u", (unsigned)port);
    }
    printf("\n");

    SlirpConfig config = {0};
    config.version = 6;
    config.in_enabled = true;
    config.vnetwork.s_addr = htonl(IP(10, 0, 2, 0));
    config.vnetmask.s_addr = htonl(IP(255, 255, 255, 0));
    config.vhost.s_addr = htonl(IP(10, 0, 2, 2));
    config.vdhcp_start.s_addr = htonl(IP(10, 0, 2, 15));
    config.vnameserver.s_addr = htonl(IP(10, 0, 2, 3));
    config.disable_host_loopback = true;
    config.disable_dhcp = true;
    static const SlirpCb callbacks = {
        .send_packet = from_slirp, .guest_error = guest_error, .clock_get_ns = now_ns,
        .timer_new_opaque = timer_new, .timer_free = timer_free, .timer_mod = timer_mod,
        .notify = notify, .register_poll_socket = socket_note,
        .unregister_poll_socket = socket_note,
    };
    slirp = slirp_new(&config, &callbacks, NULL);
    if (!slirp)
        return 1;
    printf("libslirp %s\n", slirp_version_string());
    ask_slirp_mac();

    int most_sockets = 0;
    while (!stopping) {
        uint32_t timeout = 200;
        for (int i = 0; i < LANS; i++) {
            lan *l = &lans[i];
            int up = l->peer != MCF_NO_SOCKET;
            fds[i].fd = up ? l->peer : l->listener;
            fds[i].events = (short)(POLLIN | (up && mcf_stream_queued(&l->out) ? POLLOUT : 0));
            fds[i].revents = 0;
        }
        fd_count = LANS;
        slirp_pollfds_fill_socket(slirp, &timeout, add_poll, NULL);
        if (fd_count - LANS > most_sockets)
            most_sockets = fd_count - LANS;
        int n = mcf_net_poll(fds, (unsigned)fd_count, (int)timeout);
        slirp_pollfds_poll(slirp, n < 0, get_revents, NULL);
        for (int i = 0; i < LANS; i++) {
            if (n > 0 && fds[i].revents) {
                if (lans[i].peer == MCF_NO_SOCKET)
                    lans[i].peer = mcf_net_accept(lans[i].listener);
                else if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
                    receive(i);
            }
        }
        for (int i = 0; i < LANS; i++)
            transmit(&lans[i]);
    }
    for (int i = 0; i < LANS; i++)
        printf("10.%d.0.0/24: to internet %" PRIu64 ", from internet %" PRIu64
               ", to other subnet %" PRIu64 ", blocked %" PRIu64 ", dropped %" PRIu64 "\n",
               i + 1, lans[i].to_nat, lans[i].from_nat, lans[i].to_lan,
               lans[i].blocked, lans[i].dropped);
    printf("ARP requests from libslirp %" PRIu64 ", unroutable %" PRIu64
           ", most sockets at once %d\n", arp_from_nat, nat_unroutable, most_sockets);
    slirp_cleanup(slirp);
    mcf_net_stop();
    return 0;
}
