/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * mcfabricd: runs one network in the background.
 *
 * It works in the network's own folder, where it reads active.topology and
 * creates a socket file for each host interface, which QEMU connects to, and
 * control.sock, which mcfabric-cli uses. Only programs that can open files in
 * that folder can reach it; it has no network ports.
 */
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/fabric.h"
#include "network/nat.h"
#include "network/packet.h"
#include "network/transport/frame_stream.h"
#include "platform/net.h"
#include "platform/system.h"
#include "topology/topology.h"

enum { MAX_FDS = 2048, TICK_MS = 200, CONTROL_MS = 2000 };

typedef struct {
    int iface;
    mcf_socket listener, peer;
    mcf_stream *in, *out; /* only while connected */
    uint64_t dropped;
    char path[80];
} host_port;

static mcf_topology *topology;
static mcf_fabric *fabric;
static mcf_nat *nats[MCF_MAX_DEVICES];
static host_port ports[MCF_MAX_IFACES];
static int port_count, port_of[MCF_MAX_IFACES];
static mcf_pollfd fds[MAX_FDS];
static mcf_socket control = MCF_NO_SOCKET, visitor = MCF_NO_SOCKET;
static char request[64];
static size_t request_length;
static int64_t visitor_since;
static volatile sig_atomic_t stopping;

static void on_signal(int number) { (void)number; stopping = 1; }

static void to_host(void *context, int iface, const uint8_t *frame, size_t length)
{
    (void)context;
    host_port *p = &ports[port_of[iface]];
    /* Like a real network, drop frames that the VM is too slow to take. */
    if (p->peer == MCF_NO_SOCKET || !mcf_stream_put_frame(p->out, frame, length))
        p->dropped++;
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t length)
{
    (void)context;
    if (nats[device])
        mcf_nat_send(nats[device], frame, length);
}

static void from_internet(void *context, int device, const uint8_t *frame, size_t length)
{
    (void)context;
    mcf_fabric_from_internet(fabric, device, frame, length, mcf_clock_ms());
}

static void unplug(host_port *p)
{
    mcf_net_close(p->peer);
    p->peer = MCF_NO_SOCKET;
    free(p->in);
    free(p->out);
    p->in = p->out = NULL;
    mcf_fabric_unplugged(fabric, p->iface);
}

static void plug_in(host_port *p)
{
    p->peer = mcf_net_accept(p->listener);
    if (p->peer == MCF_NO_SOCKET)
        return;
    p->in = malloc(sizeof *p->in);
    p->out = malloc(sizeof *p->out);
    if (!p->in || !p->out) {
        unplug(p);
        return;
    }
    mcf_stream_reset(p->in);
    mcf_stream_reset(p->out);
}

static void receive(host_port *p)
{
    size_t room, length;
    const uint8_t *frame;
    uint8_t *space = mcf_stream_space(p->in, &room);
    int n = mcf_net_receive(p->peer, space, room);
    if (n == MCF_IO_CLOSED)
        unplug(p);
    if (n <= 0)
        return;
    mcf_stream_commit(p->in, (size_t)n);
    int64_t now = mcf_clock_ms();
    mcf_frame_result r;
    while ((r = mcf_stream_peek_frame(p->in, &frame, &length)) == MCF_FRAME_READY) {
        mcf_fabric_from_host(fabric, p->iface, frame, length, now);
        mcf_stream_consume(p->in, MCF_FRAME_HEADER + length);
    }
    if (r == MCF_FRAME_INVALID)
        unplug(p);
}

static void transmit(host_port *p)
{
    while (p->peer != MCF_NO_SOCKET && mcf_stream_queued(p->out) > 0) {
        int n = mcf_net_send(p->peer, mcf_stream_head(p->out), mcf_stream_queued(p->out));
        if (n > 0)
            mcf_stream_consume(p->out, (size_t)n);
        else if (n == MCF_IO_CLOSED)
            unplug(p);
        else
            return;
    }
}

/* --- Control connection ---------------------------------------------------- */

static void say(const char *text)
{
    size_t length = strlen(text);
    int64_t deadline = mcf_clock_ms() + 1000;
    while (length > 0 && visitor != MCF_NO_SOCKET && mcf_clock_ms() < deadline) {
        int n = mcf_net_send(visitor, text, length);
        if (n > 0) {
            text += n;
            length -= (size_t)n;
        } else if (n == MCF_IO_CLOSED) {
            return;
        } else {
            mcf_pollfd fd = {.fd = visitor, .events = POLLOUT};
            mcf_net_poll(&fd, 1, 50);
        }
    }
}

static void say_status(void)
{
    char line[256], ip[16], mac[18];
    snprintf(line, sizeof line, "network|%s\n", topology->name);
    say(line);
    for (int i = 0; i < port_count; i++) {
        const host_port *p = &ports[i];
        const mcf_iface *x = &topology->ifaces[p->iface];
        mcf_host_status s = mcf_fabric_host_status(fabric, p->iface);
        mcf_format_ip(ip, s.ip);
        snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", s.mac[0], s.mac[1], s.mac[2],
                 s.mac[3], s.mac[4], s.mac[5]);
        snprintf(line, sizeof line,
                 "host|%s.%s|%s|%s|%s|%s|%" PRIu64 "|%" PRIu64 "|%" PRIu64 "\n",
                 topology->devices[x->device].name, x->name, topology->devices[x->device].label,
                 p->peer != MCF_NO_SOCKET ? "connected" : "empty", s.ip ? ip : "-",
                 s.has_mac ? mac : "-", s.frames_in, s.frames_out, p->dropped);
        say(line);
    }
}

static void end_visit(void)
{
    mcf_net_close(visitor);
    visitor = MCF_NO_SOCKET;
}

static void serve_visitor(void)
{
    int n = mcf_net_receive(visitor, request + request_length, sizeof request - 1 - request_length);
    if (n == MCF_IO_AGAIN)
        return;
    if (n > 0)
        request_length += (size_t)n;
    request[request_length] = '\0';
    char *end = strchr(request, '\n');
    if (!end && n > 0 && request_length < sizeof request - 1)
        return;
    if (end) {
        *end = '\0';
        if (!strcmp(request, "status"))
            say_status();
        else if (!strcmp(request, "stop"))
            stopping = 1;
        else
            say("error|unknown request\n");
    }
    end_visit();
}

/* --- Main -------------------------------------------------------------------- */

/* Picks a network for libslirp's side of NAT. These ranges are reserved for
 * use in documentation, so nothing real uses them. */
static uint32_t choose_nat_network(void)
{
    static const uint32_t choices[] = {0xC0000200, 0xC6336400, 0xCB007100};
    for (int c = 0; c < 3; c++) {
        int used = 0;
        for (int i = 0; i < topology->iface_count; i++) {
            const mcf_iface *x = &topology->ifaces[i];
            used |= x->address && !((x->address ^ choices[c]) & x->mask & 0xFFFFFF00u);
        }
        if (!used)
            return choices[c];
    }
    return choices[0];
}

static int open_sockets(void)
{
    for (int i = 0; i < topology->iface_count; i++) {
        const mcf_iface *x = &topology->ifaces[i];
        if (topology->devices[x->device].type != MCF_HOST)
            continue;
        host_port *p = &ports[port_count];
        port_of[i] = port_count++;
        p->iface = i;
        p->peer = MCF_NO_SOCKET;
        snprintf(p->path, sizeof p->path, "%s.%s.sock", topology->devices[x->device].name, x->name);
        p->listener = mcf_net_listen_file(p->path);
        if (p->listener == MCF_NO_SOCKET) {
            fprintf(stderr, "cannot create %s\n", p->path);
            return 0;
        }
    }
    control = mcf_net_listen_file("control.sock");
    if (control == MCF_NO_SOCKET)
        fprintf(stderr, "cannot create control.sock\n");
    return control != MCF_NO_SOCKET;
}

static void run(void)
{
    int64_t next_tick = 0;
    while (!stopping) {
        int count = 0, timeout = TICK_MS;
        for (int i = 0; i < port_count; i++) {
            host_port *p = &ports[i];
            int up = p->peer != MCF_NO_SOCKET;
            fds[count].fd = up ? p->peer : p->listener;
            fds[count].events = (short)(POLLIN | (up && mcf_stream_queued(p->out) ? POLLOUT : 0));
            fds[count++].revents = 0;
        }
        int control_fd = count;
        fds[count].fd = visitor != MCF_NO_SOCKET ? visitor : control;
        fds[count].events = POLLIN;
        fds[count++].revents = 0;
        for (int d = 0; d < topology->device_count; d++)
            if (nats[d])
                mcf_nat_before_poll(nats[d], fds, &count, MAX_FDS, &timeout);

        int n = mcf_net_poll(fds, (unsigned)count, timeout);
        for (int d = 0; d < topology->device_count; d++)
            if (nats[d])
                mcf_nat_after_poll(nats[d], fds, n < 0);
        for (int i = 0; n > 0 && i < port_count; i++) {
            if (!fds[i].revents)
                continue;
            if (ports[i].peer == MCF_NO_SOCKET)
                plug_in(&ports[i]);
            else if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
                receive(&ports[i]);
        }
        int64_t now = mcf_clock_ms();
        if (now >= next_tick) {
            mcf_fabric_tick(fabric, now);
            next_tick = now + TICK_MS;
        }
        for (int i = 0; i < port_count; i++)
            transmit(&ports[i]);
        if (n > 0 && fds[control_fd].revents) {
            if (visitor == MCF_NO_SOCKET) {
                visitor = mcf_net_accept(control);
                visitor_since = now;
                request_length = 0;
            } else {
                serve_visitor();
            }
        } else if (visitor != MCF_NO_SOCKET && now - visitor_since > CONTROL_MS) {
            end_visit();
        }
    }
}

int main(void)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet};
    int result = 1;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    topology = malloc(sizeof *topology);
    if (!topology || !mcf_net_start())
        return 1;
    if (!mcf_topology_load(topology, "active.topology")) {
        fprintf(stderr, "%s\n", topology->error);
        return 1;
    }
    uint32_t nat_network = choose_nat_network();
    fabric = mcf_fabric_new(topology, &callbacks, NULL, mcf_nat_dns(nat_network));
    int ok = fabric != NULL;
    for (int i = 0; ok && i < topology->iface_count; i++) {
        int device = topology->ifaces[i].device;
        if (topology->ifaces[i].nat &&
            !(nats[device] = mcf_nat_new(nat_network, device, from_internet, NULL))) {
            fprintf(stderr, "cannot start internet access\n");
            ok = 0;
        }
    }
    if (ok && open_sockets()) {
        run();
        result = 0;
    }
    if (visitor != MCF_NO_SOCKET)
        end_visit();
    mcf_net_close(control);
    mcf_remove_file("control.sock");
    for (int i = 0; i < port_count; i++) {
        if (ports[i].peer != MCF_NO_SOCKET)
            unplug(&ports[i]);
        mcf_net_close(ports[i].listener);
        mcf_remove_file(ports[i].path);
    }
    for (int d = 0; d < topology->device_count; d++)
        mcf_nat_free(nats[d]);
    mcf_fabric_free(fabric);
    free(topology);
    mcf_net_stop();
    return result;
}
