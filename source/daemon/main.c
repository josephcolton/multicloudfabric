/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * mcfabricd: runs one network in the background.
 *
 * It works in the network's own folder, where it reads active.topology and
 * creates a socket file for each host interface, which QEMU connects to, and
 * control.sock, which mcfabric-cli uses. Only programs that can open files in
 * that folder can reach it. It has no network ports, except those that were asked
 * for to reach VMs by SSH, which only programs on this computer can use.
 */
#include <ctype.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "network/fabric.h"
#include "network/nat.h"
#include "network/packet.h"
#include "network/replay.h"
#include "network/schedule.h"
#include "network/transport/frame_stream.h"
#include "platform/net.h"
#include "platform/system.h"
#include "topology/topology.h"

enum { MAX_FDS = 4096, MAX_CAPTURES = 16, MAX_WORDS = 14, TICK_MS = 200, CONTROL_MS = 2000,
       PROBE_MS = 2000, TCP_PROBE_MS = 3000, FIRST_DOOR = 2201, DOOR_TRIES = 200 };

typedef struct {
    int iface;
    mcf_socket listener, peer;
    mcf_stream *in, *out; /* only while connected */
    uint64_t missed; /* frames that the VM was too slow to take */
    char path[80];
    /* For SSH from this computer. It goes straight to the VM, not over the
     * lab's links, so that slow or cut links do not get in its way. */
    int door_port;          /* 0 if nobody asked for it */
    mcf_nat *door;          /* only while the VM's address is known */
    uint32_t guest, self;   /* that address, and the one it seems to come from */
} host_port;

static mcf_topology *topology;
static mcf_fabric *fabric;
static mcf_schedule *schedule;
static mcf_replay *replay;
static mcf_nat *nats[MCF_MAX_DEVICES];
static host_port ports[MCF_MAX_IFACES];
static int port_count, port_of[MCF_MAX_IFACES];
static mcf_pollfd fds[MAX_FDS];
static mcf_socket control = MCF_NO_SOCKET, visitor = MCF_NO_SOCKET;
static char request[2048];
static size_t request_length;
static int64_t visitor_since;
static int probing; /* how long the visitor waits for the answer to a probe, in ms */
static volatile sig_atomic_t stopping;

typedef struct {
    FILE *file;
    int iface;
    uint64_t frames, bytes, most; /* it ends by itself at 'most' bytes, unless that is 0 */
    char path[1024];
} capture;
static capture captures[MAX_CAPTURES];

static void on_signal(int number) { (void)number; stopping = 1; }

static void to_host(void *context, int iface, const uint8_t *frame, size_t length)
{
    (void)context;
    host_port *p = &ports[port_of[iface]];
    /* Like a real network, drop frames that the VM is too slow to take. */
    if (p->peer != MCF_NO_SOCKET && !mcf_stream_put_frame(p->out, frame, length))
        p->missed++;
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
    mcf_fabric_from_internet(fabric, device, frame, length, mcf_clock_ns());
}

/* --- Doors: SSH from this computer to a VM ----------------------------------- */

static const uint8_t door_mac[6] = {0x02, 0x4D, 0x44, 0, 0, 1};

static void through_door(void *context, int device, const uint8_t *frame, size_t length)
{
    host_port *p = context;
    uint8_t f[MCF_ETH_MAX];
    mcf_host_status s = mcf_fabric_host_status(fabric, p->iface);
    (void)device;
    if (length > sizeof f || p->peer == MCF_NO_SOCKET)
        return;
    memcpy(f, frame, length);
    memcpy(f, s.own_ip == p->guest ? s.own_mac : s.mac, 6);
    memcpy(f + 6, door_mac, 6);
    mcf_stream_put_frame(p->out, f, length);
}

/* Takes a frame that is for the door, so that the lab never sees it. */
static int door_takes(host_port *p, const uint8_t *f, size_t n)
{
    if (!p->door || n < 42)
        return 0;
    if (mcf_get16(f + 12) == MCF_TYPE_ARP) {
        uint8_t reply[60] = {0};
        if (mcf_get16(f + 20) != 1 || mcf_get32(f + 38) != p->self || mcf_get32(f + 28) != p->guest)
            return 0;
        memcpy(reply, f + 6, 6);
        memcpy(reply + 6, door_mac, 6);
        memcpy(reply + 12, f + 12, 8); /* the kinds of address */
        mcf_put16(reply + 20, 2);
        memcpy(reply + 22, door_mac, 6);
        mcf_put32(reply + 28, p->self);
        memcpy(reply + 32, f + 22, 10); /* who asked */
        mcf_stream_put_frame(p->out, reply, sizeof reply);
        return 1;
    }
    if (mcf_get16(f + 12) != MCF_TYPE_IP || mcf_get32(f + 30) != p->self)
        return 0;
    size_t l4 = MCF_ETH + (size_t)(f[14] & 15) * 4;
    /* Only answers from SSH: the VM cannot start a connection this way. */
    if (f[23] == MCF_TCP && !(mcf_get16(f + 20) & 0x3FFF) && n >= l4 + 20 && mcf_get16(f + l4) == 22 &&
        (f[l4 + 13] & 0x12) != 0x02)
        mcf_nat_send(p->door, f, n);
    return 1;
}

static void close_door(host_port *p)
{
    mcf_nat_free(p->door);
    p->door = NULL;
}

/* Opens the door, or moves it if the VM's address changed. It is closed while
 * the VM is away, so that connections are refused at once. */
static void update_door(host_port *p)
{
    uint32_t guest, mask, self = p->self;
    if (!mcf_fabric_neighborhood(fabric, p->iface, &guest, &mask, &self)) {
        close_door(p);
        return;
    }
    if (p->door && guest == p->guest && self == p->self)
        return;
    close_door(p);
    p->guest = guest;
    p->self = self;
    p->door = mcf_nat_door(guest, self, mask, through_door, p);
    if (p->door && !mcf_nat_open_port(p->door, p->door_port, guest))
        close_door(p);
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
    int64_t now = mcf_clock_ns();
    mcf_frame_result r;
    while ((r = mcf_stream_peek_frame(p->in, &frame, &length)) == MCF_FRAME_READY || r == MCF_FRAME_TOO_BIG) {
        if (r == MCF_FRAME_TOO_BIG || !door_takes(p, frame, length)) /* the lab counts those that are too big */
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

/* --- Packet capture ---------------------------------------------------------- */

/* Writes numbers the way this computer stores them; the first number in the
 * file tells Wireshark which way that is. */
static void write_words(FILE *file, const uint32_t *words, size_t count)
{
    fwrite(words, sizeof *words, count, file);
}

static void end_capture(capture *c)
{
    fclose(c->file);
    c->file = NULL;
    for (int i = 0; i < MAX_CAPTURES; i++)
        if (captures[i].file && captures[i].iface == c->iface)
            return;
    mcf_fabric_capture(fabric, c->iface, 0);
}

static void on_frame(void *context, int iface, const uint8_t *frame, size_t length, int64_t now)
{
    /* Frames carry the network's own steady clock; show it as a time of day. */
    static int64_t offset;
    (void)context;
    if (!offset) {
        struct timespec t;
        timespec_get(&t, TIME_UTC);
        offset = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec - mcf_clock_ns();
    }
    int64_t at = now + offset;
    const uint32_t header[4] = {(uint32_t)(at / 1000000000), (uint32_t)(at % 1000000000),
                                (uint32_t)length, (uint32_t)length};
    for (int i = 0; i < MAX_CAPTURES; i++)
        if (captures[i].file && captures[i].iface == iface) {
            write_words(captures[i].file, header, 4);
            fwrite(frame, 1, length, captures[i].file);
            captures[i].frames++;
            captures[i].bytes += sizeof header + length;
            if (captures[i].most && captures[i].bytes >= captures[i].most)
                end_capture(&captures[i]);
        }
}

/* Lets a capture be opened while it is running, and stops it if the disk is full. */
static void flush_captures(void)
{
    for (int i = 0; i < MAX_CAPTURES; i++)
        if (captures[i].file && (fflush(captures[i].file) != 0 || ferror(captures[i].file)))
            end_capture(&captures[i]);
}

static const char *start_capture(int iface, const char *path, uint64_t most)
{
    /* The classic pcap format, with nanoseconds: magic, version, two unused
     * fields, longest frame, and Ethernet. */
    static const uint32_t start[6] = {0xA1B23C4D, 0x00040002, 0, 0, 65535, 1};
    capture *free_slot = NULL;
    for (int i = 0; i < MAX_CAPTURES; i++) {
        if (captures[i].file && captures[i].iface == iface)
            return "this interface is already being captured";
        if (!captures[i].file)
            free_slot = &captures[i];
    }
    if (!free_slot)
        return "too many captures are running";
    FILE *file = fopen(path, "wbx");
    if (!file)
        return "the capture file cannot be created; it must not exist yet";
    write_words(file, start, 6);
    *free_slot = (capture){.file = file, .iface = iface, .most = most};
    snprintf(free_slot->path, sizeof free_slot->path, "%s", path);
    mcf_fabric_capture(fabric, iface, 1);
    fflush(file);
    return NULL;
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

static void say_address6(const mcf_iface *x, const mcf_ip6 *address)
{
    char line[256], ip[MCF_IP6_TEXT];
    if (mcf_ip6_is_none(address))
        return;
    mcf_ip6_format(ip, address);
    snprintf(line, sizeof line, "ipv6|%s.%s|%s\n", topology->devices[x->device].name, x->name, ip);
    say(line);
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
                 s.has_mac ? mac : "-", s.frames_in, s.frames_out, p->missed);
        say(line);
        say_address6(x, &s.ip6);
        if (p->door) {
            snprintf(line, sizeof line, "ssh|%s.%s|%d\n", topology->devices[x->device].name, x->name,
                     p->door_port);
            say(line);
        }
    }
    for (int i = 0; i < topology->iface_count; i++) {
        const mcf_iface *x = &topology->ifaces[i];
        if (topology->devices[x->device].type != MCF_TEST)
            continue;
        mcf_format_ip(ip, x->address);
        snprintf(line, sizeof line, "test|%s.%s|%s|%s\n", topology->devices[x->device].name, x->name,
                 topology->devices[x->device].label, ip);
        say(line);
        say_address6(x, &x->address6);
    }
    /* What failed, or was made to. */
    for (int d = 0; d < topology->device_count; d++)
        if (!mcf_fabric_is_on(fabric, d)) {
            snprintf(line, sizeof line, "off|%s\n", topology->devices[d].name);
            say(line);
        }
    for (int i = 0; i < topology->link_count; i++)
        if (mcf_fabric_link(fabric, topology->links[i].a)->down & MCF_CUT) {
            const mcf_iface *x = &topology->ifaces[topology->links[i].a];
            snprintf(line, sizeof line, "cut|%s.%s\n", topology->devices[x->device].name, x->name);
            say(line);
        }
}

static void end_visit(void);

/* --- Pings from a device ----------------------------------------------------- */

/* Finds the address of a device or interface, or reads one. Returns 0 if there
 * is none. */
static uint32_t find_address(const char *name) { return mcf_fabric_address(fabric, name); }

static int find_device(const char *name)
{
    for (int d = 0; d < topology->device_count; d++)
        if (!strcmp(topology->devices[d].name, name))
            return d;
    return -1;
}

static const char *start_probe(const char *from, const char *to, const char *ttl, const char *tcp)
{
    int i = mcf_topology_find(topology, from), hops = atoi(ttl), port = tcp ? atoi(tcp) : 0;
    int device = i < 0 ? -1 : topology->ifaces[i].device;
    /* "ipv6:server" is its IPv6 address. One that is written out needs no such hint. */
    const int hint = !strncmp(to, "ipv6:", 5), six = hint || strchr(to, ':') != NULL;
    mcf_ip6 dest6;
    uint32_t dest = six ? 0 : find_address(to);
    if (find_device(from) >= 0)
        device = find_device(from);
    if (device < 0 || (topology->devices[device].type != MCF_TEST && topology->devices[device].type != MCF_ROUTER))
        return "only a test host or router can send pings, and there is none of that name";
    if (!mcf_fabric_is_on(fabric, device))
        return "that device is turned off";
    if (six ? !mcf_fabric_address6(fabric, to + (hint ? 5 : 0), &dest6) : !dest)
        return six ? "that is not an IPv6 address, or a device whose IPv6 address is known" :
                     "that is not an address, or a device whose address is known";
    int has6 = 0;
    for (int k = 0; k < topology->iface_count; k++)
        has6 |= topology->ifaces[k].device == device && topology->ifaces[k].bits6;
    if (six && !has6)
        return "the device that sends the pings has no IPv6 address";
    if (hops < 1 || hops > 64)
        return "the time to live must be from 1 to 64";
    if (tcp && (port < 1 || port > 65535))
        return "the port must be from 1 to 65535";
    if (six)
        mcf_fabric_probe6(fabric, device, &dest6, hops, port, mcf_clock_ns());
    else
        mcf_fabric_probe(fabric, device, dest, hops, port, mcf_clock_ns());
    probing = tcp ? TCP_PROBE_MS : PROBE_MS;
    return NULL;
}

/* Answers the visitor once the probe is answered, or has waited long enough. */
static void finish_probe(void)
{
    static const char *const kinds[] = {"timeout", "timeout", "reply", "expired", "unreachable", "refused"};
    mcf_probe r = mcf_fabric_probe_result(fabric);
    char line[140], ip[MCF_IP6_TEXT];
    if (r.state == MCF_PROBE_WAITING && mcf_clock_ms() - visitor_since < probing)
        return;
    if (r.six)
        mcf_ip6_format(ip, &r.from6);
    else
        mcf_format_ip(ip, r.from);
    snprintf(line, sizeof line, "probe|%s|%s|%" PRId64 "|%d\n", kinds[r.state], ip, r.time_ns / 1000, r.code);
    say(line);
    end_visit();
}

/* --- What devices know ------------------------------------------------------- */

/* Whose MAC address this is, such as "r1.int1", or "-". */
static void find_owner(char *out, size_t size, const uint8_t mac[6])
{
    snprintf(out, size, "-");
    for (int i = 0; i < topology->iface_count; i++) {
        const mcf_iface *x = &topology->ifaces[i];
        int host = topology->devices[x->device].type == MCF_HOST;
        mcf_host_status s = {0};
        if (host)
            s = mcf_fabric_host_status(fabric, i);
        if (host ? s.has_mac && !memcmp(s.mac, mac, 6) : x->address && !memcmp(x->mac, mac, 6)) {
            snprintf(out, size, "%s.%s", topology->devices[x->device].name, x->name);
            return;
        }
    }
}

/* An ARP or MAC address table, one entry on each line, after a line with its kind. */
static const char *say_learned(const char *name, int arp)
{
    static mcf_learned table[MCF_MAX_LEARNED];
    char line[256], ip[MCF_IP6_TEXT], mac[18], vlan[16], owner[MCF_DEVICE_NAME + MCF_IFACE_NAME + 1];
    int device = find_device(name);
    if (device < 0)
        return "there is no device of that name";
    if (topology->devices[device].type == MCF_HOST)
        return "a host's tables are inside its virtual machine; use 'ip neigh' and 'ip route' there";
    if (arp && mcf_is_switch(topology, device))
        return "a switch has no ARP table, but it has a MAC address table";
    if (!arp && !mcf_is_switch(topology, device))
        return "only a switch has a MAC address table; this has an ARP table";
    say(arp ? "table|arp\n" : topology->has_vlans[device] ? "table|vlan\n" : "table|mac\n");
    int count = mcf_fabric_learned(fabric, device, table);
    for (int i = 0; i < count; i++) {
        const mcf_learned *e = &table[i];
        const uint8_t *m = e->mac;
        snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        find_owner(owner, sizeof owner, m);
        uint32_t old;
        if (mcf_ip6_is_ip(&e->ip, &old))
            mcf_format_ip(ip, old);
        else
            mcf_ip6_format(ip, &e->ip);
        snprintf(vlan, sizeof vlan, e->vlan ? "%d" : "-", e->vlan);
        snprintf(line, sizeof line, "%s|%s|%s|%s|%" PRId64 "|%s\n", arp ? "arp" : "mac", arp ? ip : vlan,
                 e->known ? mac : "-", topology->ifaces[e->iface].name, e->age_ms / 1000, e->known ? owner : "-");
        say(line);
    }
    return NULL;
}

/* A routing table, after a line that says what routes are chosen by. */
static const char *say_routes(const char *name)
{
    static mcf_route_entry table[MCF_ROUTE_ROWS];
    char line[256], network[MCF_IP6_TEXT], via[MCF_IP6_TEXT], hops[16], measure[40];
    int device = find_device(name), mode = topology->routing;
    if (device < 0)
        return "there is no device of that name";
    if (topology->devices[device].type == MCF_HOST)
        return "a host's tables are inside its virtual machine; use 'ip neigh' and 'ip route' there";
    if (mcf_is_switch(topology, device))
        return "a switch has no routing table, but it has a MAC address table";
    snprintf(line, sizeof line, "routing|%s\n", mcf_routing_names[mode]);
    say(line);
    int count = mcf_fabric_routes(fabric, device, table);
    for (int i = 0; i < count; i++) {
        const mcf_route_entry *e = &table[i];
        int bits = 0;
        for (uint32_t m = e->mask; m; m <<= 1)
            bits++;
        if (e->six) {
            bits = e->bits6;
            mcf_ip6_format(network, &e->network6);
            mcf_ip6_format(via, &e->via6);
        } else {
            mcf_format_ip(network, e->network);
            mcf_format_ip(via, e->way.via);
        }
        snprintf(hops, sizeof hops, e->hops < 0 ? "-" : "%d", e->hops);
        if (mode == MCF_MANUAL)
            snprintf(measure, sizeof measure, e->unusable ? "unusable" : e->manual ? "manual" : "-");
        else if (mode == MCF_BY_HOPS || e->direct || e->hops < 0 || e->way.iface < 0)
            snprintf(measure, sizeof measure, "-");
        else if (mode == MCF_BY_LATENCY)
            snprintf(measure, sizeof measure, "%g ms", (double)e->delay_us / 1000);
        else if (e->bandwidth_bps)
            snprintf(measure, sizeof measure, "%g Mbps", (double)e->bandwidth_bps / 1e6);
        else
            snprintf(measure, sizeof measure, "unlimited");
        snprintf(line, sizeof line, "route|%s/%d|%s|%s|%s|%s\n", network, bits,
                 e->direct ? "direct" : e->way.iface < 0 ? "internet" : via,
                 e->way.iface < 0 ? "-" : topology->ifaces[e->way.iface].name, hops, measure);
        say(line);
    }
    return NULL;
}

/* What can change while the network runs and should be kept, as lines of a topology file. */
static void say_kept(void)
{
    const mcf_manual_routes *all = mcf_fabric_manual(fabric);
    mcf_firewall *w = mcf_fabric_firewall(fabric);
    char line[256], to[MCF_IP6_TEXT + 4], via[MCF_IP6_TEXT], service[24];
    for (int i = 0; i < all->count; i++) {
        mcf_route_format(to, via, &all->list[i]);
        snprintf(line, sizeof line, "keep|%s|-route|%s|%s\n", topology->devices[all->list[i].device].name, to, via);
        say(line);
    }
    for (int d = 0; d < topology->device_count; d++) {
        const char *name = topology->devices[d].name;
        mcf_rule_status r;
        uint64_t packets;
        for (int i = 1; mcf_firewall_rule(w, d, i, &r); i++) {
            mcf_rule_service(service, &r.set);
            snprintf(line, sizeof line, "keep|%s|-rule|%s|%s|%s|%s\n", name, mcf_verdict_names[r.set.verdict], r.set.from, r.set.to, service);
            say(line);
        }
        const mcf_verdict rest = mcf_firewall_rest(w, d, &packets);
        if (rest != MCF_ALLOW) {
            snprintf(line, sizeof line, "keep|%s|-otherwise|%s\n", name, mcf_verdict_names[rest]);
            say(line);
        }
    }
}

/* firewall|show|r1, firewall|add|r1|0|allow|any|server|tcp/80, where 0 is the end, firewall|change with the
 * same, firewall|remove|r1|2, firewall|move|r1|2|1, or firewall|otherwise|r1|block. */
static const char *firewall_request(char **word, int count)
{
    mcf_firewall *w = mcf_fabric_firewall(fabric);
    const int router = count >= 2 ? find_device(word[1]) : -1;
    if (router < 0 || topology->devices[router].type != MCF_ROUTER)
        return "there is no router of that name";
    const int at = count >= 3 && isdigit((unsigned char)word[2][0]) ? atoi(word[2]) : -1;
    mcf_rule rule;
    mcf_verdict verdict;
    if (count == 2 && !strcmp(word[0], "show")) {
        char line[256], service[24];
        mcf_rule_status r;
        uint64_t packets;
        say("firewall\n");
        for (int i = 1; mcf_firewall_rule(w, router, i, &r); i++) {
            mcf_rule_service(service, &r.set);
            snprintf(line, sizeof line, "rule|%d|%s|%s|%s|%s|%" PRIu64 "\n", i, mcf_verdict_names[r.set.verdict], r.set.from, r.set.to,
                     service, r.packets);
            say(line);
        }
        verdict = mcf_firewall_rest(w, router, &packets);
        snprintf(line, sizeof line, "otherwise|%s|%" PRIu64 "\n", mcf_verdict_names[verdict], packets);
        say(line);
        return NULL;
    }
    if (count == 3 && !strcmp(word[0], "otherwise")) {
        if (!mcf_read_verdict(word[2], &verdict))
            return "write allow, block or reject";
        mcf_firewall_otherwise(w, router, verdict);
        return NULL;
    }
    if (at < 0)
        return "a rule is named by its number, as in 'firewall show'";
    if (count == 7 && (!strcmp(word[0], "add") || !strcmp(word[0], "change"))) {
        const char *wrong = mcf_rule_read(topology, &rule, router, word + 3, 4);
        return wrong ? wrong : word[0][0] == 'a' ? mcf_firewall_add(w, &rule, at) : mcf_firewall_change(w, &rule, at);
    }
    if (count == 3 && !strcmp(word[0], "remove"))
        return mcf_firewall_remove(w, router, at);
    if (count == 4 && !strcmp(word[0], "move"))
        return mcf_firewall_move(w, router, at, atoi(word[3]));
    return "unknown request";
}

/* route|add|r1|10.0.2.0/24|10.0.12.2, or route|remove|r1|10.0.2.0/24. */
static const char *route_request(char **word, int count)
{
    if (count < 3)
        return "unknown request";
    const int device = find_device(word[1]);
    if (device < 0 || topology->devices[device].type != MCF_ROUTER)
        return "there is no router of that name";
    if (topology->routing != MCF_MANUAL)
        return "the routers of this network find their routes themselves; choose manual routing in the editor, or "
               "write routing=manual in its topology file";
    if (!strcmp(word[0], "add")) {
        mcf_manual_route r;
        const char *wrong = mcf_route_read(topology, &r, device, word + 2, count - 2);
        return wrong ? wrong : mcf_fabric_add_route(fabric, &r);
    }
    mcf_manual_route r = {.device = device};
    if (count != 3 || strcmp(word[0], "remove") != 0)
        return "unknown request";
    if (!mcf_route_read_network(word[2], &r))
        return "a route leads to a network such as 10.0.2.0/24 or fd00:2::/64, or to 'default', or for IPv6 to '::/0'";
    return mcf_fabric_remove_route(fabric, &r);
}

/* Describes one direction of a link or path. 'cost' is that of its traffic, or -1. */
static void say_pipe(const char *kind, const char *from, const char *to, const mcf_pipe *p, double cost)
{
    char line[512], settings[128];
    mcf_settings_format(settings, sizeof settings, &p->settings);
    snprintf(line, sizeof line, "%s|%s|%s|%s|%" PRIu64 "|%" PRIu64 "|%" PRIu64 "|%" PRIu64 "|%" PRIu64 "|%" PRIu64 "|%.9f\n",
             kind, from, to, p->down & MCF_CUT ? "down" : p->down ? "device off" : settings, p->passed, p->lost, p->dropped, p->bytes, p->delayed_us,
             p->settings.bandwidth_bps, cost);
    say(line);
}

static const char *region_of(int iface)
{
    return topology->devices[topology->ifaces[mcf_topology_peer(topology, iface)].device].name;
}

static int is_region(int iface)
{
    return topology->devices[topology->ifaces[iface].device].type == MCF_BACKBONE;
}

/* What traffic between two regions cost, or -1 if it has no price. */
static double path_cost(int a, int b)
{
    const mcf_region_cost *c = mcf_book_region(mcf_fabric_egress(fabric), topology->ifaces[a].region, topology->ifaces[b].region);
    return c->priced ? c->cost : -1;
}

static void say_links(void)
{
    char end[2][MCF_DEVICE_NAME + MCF_IFACE_NAME + 1], clock[40];
    snprintf(clock, sizeof clock, "clock|%" PRId64 "\n", mcf_clock_ns() / 1000); /* to work out rates */
    say(clock);
    for (int i = 0; i < topology->link_count; i++) {
        int side[2] = {topology->links[i].a, topology->links[i].b};
        if (is_region(side[0]))
            continue; /* a region's connection to its own backbone */
        for (int k = 0; k < 2; k++)
            snprintf(end[k], sizeof end[k], "%s.%s",
                     topology->devices[topology->ifaces[side[k]].device].name,
                     topology->ifaces[side[k]].name);
        for (int k = 0; k < 2; k++)
            say_pipe("link", end[k], end[!k], mcf_fabric_link(fabric, side[k]),
                     mcf_book_cost(mcf_fabric_egress(fabric), side[k]));
    }
    for (int a = 0; a < topology->iface_count; a++)
        for (int b = 0; is_region(a) && b < topology->iface_count; b++)
            if (a != b && topology->ifaces[a].device == topology->ifaces[b].device)
                say_pipe("path", region_of(a), region_of(b), mcf_fabric_path(fabric, a, b), path_cost(a, b));
    for (int i = 0; i < MAX_CAPTURES; i++)
        if (captures[i].file) {
            const mcf_iface *x = &topology->ifaces[captures[i].iface];
            char line[1200];
            snprintf(line, sizeof line, "capture|%s.%s|%" PRIu64 "|%s\n", topology->devices[x->device].name, x->name,
                     captures[i].frames, captures[i].path);
            say(line);
        }
}

/* Applies changes to both directions, or to neither if one is not valid. */
static const char *change(mcf_pipe *pipes[2], const mcf_link_settings *original[2], char **word,
                          int count)
{
    mcf_link_settings s[2] = {pipes[0]->settings, pipes[1]->settings};
    int down = pipes[0]->down & MCF_CUT, delays = 0;
    if (count == 0)
        return "nothing to change was given";
    for (int i = 0; i < count; i++) {
        delays += !strncmp(word[i], "delay=", 6) || !strncmp(word[i], "rtt=", 4);
        if (mcf_is_vlan_setting(word[i]))
            return "VLANs can only be changed in the topology file, before the network starts";
        if (!strcmp(word[i], "down") || !strcmp(word[i], "up")) {
            down = word[i][0] == 'd';
        } else if (!strcmp(word[i], "reset")) {
            s[0] = *original[0];
            s[1] = *original[1];
            down = 0;
        } else if (!mcf_settings_apply(&s[0], word[i]) || !mcf_settings_apply(&s[1], word[i])) {
            return "a setting is not valid; write settings as in a topology file, such as "
                   "delay=20ms, loss=1%, bandwidth=10mbps or mtu=1400";
        }
    }
    if (delays > 1)
        return "use only one of 'delay' and 'rtt'";
    for (int k = 0; k < 2; k++) {
        pipes[k]->settings = s[k];
        pipes[k]->down = (pipes[k]->down & ~MCF_CUT) | (down ? MCF_CUT : 0);
    }
    mcf_fabric_cut(fabric, mcf_clock_ns());
    return NULL;
}

/* Lets programs on this computer reach a VM by SSH, and says at which port. */
static const char *open_door(const char *host, const char *wanted)
{
    int i = mcf_topology_find(topology, host), port = wanted ? atoi(wanted) : 0;
    uint32_t guest, mask, self = 0;
    if (i < 0 || topology->devices[topology->ifaces[i].device].type != MCF_HOST)
        return "there is no host of that name; if it has several interfaces, name one, such as client.int1";
    host_port *p = &ports[port_of[i]];
    if (wanted && !strcmp(wanted, "off")) {
        close_door(p);
        p->door_port = 0;
        return NULL;
    }
    if (wanted && (port < 1024 || port > 65535))
        return "the port must be from 1024 to 65535, or 'off'";
    if (!mcf_fabric_neighborhood(fabric, i, &guest, &mask, &self))
        return p->peer == MCF_NO_SOCKET ? "no virtual machine is running there" :
               "its virtual machine has no address yet; try again when it has started";
    if (port && port != p->door_port)
        close_door(p);
    if (p->door_port && !port)
        port = p->door_port;
    for (int k = 0; k < (port ? 1 : DOOR_TRIES); k++) {
        p->door_port = port ? port : FIRST_DOOR + port_of[i] + k;
        update_door(p);
        if (p->door) {
            char line[32];
            snprintf(line, sizeof line, "ssh|%d\n", p->door_port);
            say(line);
            return NULL;
        }
    }
    p->door_port = 0;
    return "that port of this computer is in use";
}

/* --- Test hosts ------------------------------------------------------------ */

static void say_traffic(void)
{
    static const char *const states[] = {"off", "waiting", "running", "done"};
    mcf_traffic *traffic = mcf_fabric_traffic(fabric, mcf_clock_ns());
    const int64_t now = mcf_clock_ns();
    char line[512], settings[160], ip[MCF_IP6_TEXT], arrived[80];
    mcf_listener_status l;
    mcf_flow_status s;
    snprintf(line, sizeof line, "clock|%" PRId64 "\n", now / 1000);
    say(line);
    for (int i = 0; mcf_traffic_listener(traffic, i, &l); i++) {
        uint32_t four;
        if (mcf_ip6_is_ip(&l.from, &four))
            mcf_format_ip(ip, four);
        else
            mcf_ip6_format(ip, &l.from);
        snprintf(line, sizeof line, "listen|%s|%s/%u|%s|%" PRIu64 "|%" PRIu64 "|%s|%s\n", topology->devices[l.set.device].name,
                 l.set.tcp ? "tcp" : "udp", l.set.port, l.on ? "running" : "off", l.packets, l.bytes, mcf_ip6_is_none(&l.from) ? "-" : ip, l.set.at_start ? "start=auto" : "");
        say(line);
    }
    mcf_forward_status w;
    for (int i = 0; mcf_relay_rule(mcf_fabric_relay(fabric), i, now, &w); i++) {
        snprintf(line, sizeof line, "forward|%s|%s/%u|%s|%u|%s|%" PRIu64 "|%" PRIu64 "|%d|%s\n", topology->devices[w.set.device].name,
                 w.set.tcp ? "tcp" : "udp", w.set.port, w.set.to, w.set.to_port, w.on ? "running" : "off", w.packets, w.bytes,
                 w.connections, w.note);
        say(line);
    }
    for (int i = 0; mcf_traffic_stream(traffic, i, now, &s); i++) {
        mcf_flow_format(settings, sizeof settings, &s.set);
        snprintf(arrived, sizeof arrived, "-|-|-|-");
        if (s.known)
            snprintf(arrived, sizeof arrived, "%" PRIu64 "|%" PRIu64 "|%" PRIu64 "|%" PRIu64, s.received, s.received_bytes, s.lost, s.delay_us);
        snprintf(line, sizeof line, "send|%s|%s|%s|%s|%s|%" PRIu64 "|%" PRIu64 "|%s|%" PRId64 "|%s\n",
                 topology->devices[s.set.device].name, s.set.name, s.set.to, settings, states[s.state], s.sent, s.sent_bytes,
                 arrived, s.elapsed_ms, s.note);
        if (s.set.type == MCF_FLOW_TCP) {
            line[strlen(line) - 1] = '\0';
            say(line);
            snprintf(line, sizeof line, "|%s|%.2f|%.2f|%.3f|%" PRIu64 "\n", s.phase, s.tcp.window, s.tcp.threshold, s.tcp.rtt_ms, s.timeouts);
        }
        say(line);
    }
}

/* traffic, traffic|start|DEVICE|NAME, and so on. */
static const char *traffic_request(char **word, int count)
{
    mcf_traffic *traffic = mcf_fabric_traffic(fabric, mcf_clock_ns());
    if (count == 0) {
        say_traffic();
        return NULL;
    }
    const int on = !strcmp(word[0], "start"), all = count == 1;
    const int device = all ? -1 : find_device(word[1]);
    if (!all && (device < 0 || topology->devices[device].type != MCF_TEST))
        return "there is no test host of that name";
    mcf_relay *relay = mcf_fabric_relay(fabric);
    if (count == 3 && mcf_relay_has(relay, device, word[2]) && (on || !strcmp(word[0], "stop")))
        return mcf_relay_switch(relay, device, word[2], on);
    if (count == 3 && mcf_relay_has(relay, device, word[2]) && !strcmp(word[0], "remove"))
        return mcf_relay_remove(relay, device, word[2]);
    if (count >= 3 && !strcmp(word[0], "forward")) {
        mcf_forward w = {.device = device};
        mcf_listener_status l;
        const char *wrong = mcf_forward_read(&w, word + 2, count - 2);
        for (int i = 0; !wrong && mcf_traffic_listener(traffic, i, &l); i++)
            if (l.set.device == device && l.set.port == w.port && l.set.tcp == w.tcp)
                wrong = "it already listens at that port";
        if (!wrong)
            wrong = mcf_forward_problem(topology, &w);
        return wrong ? wrong : mcf_relay_add(relay, &w);
    }
    if (count <= 3 && (on || !strcmp(word[0], "stop")))
        return mcf_traffic_switch(traffic, device, count == 3 ? word[2] : NULL, on, mcf_clock_ns());
    if (count == 4 && !strcmp(word[0], "window")) {
        static mcf_tcp_moment past[MCF_TCP_MOMENTS];
        char text[6000];
        const int most = mcf_traffic_moments(traffic, device, word[2], strtoll(word[3], NULL, 10) * 1000, past, MCF_TCP_MOMENTS);
        size_t n = 0;
        if (most < 0)
            return "there is no TCP stream of that name";
        for (int i = 0; i < most; i++) {
            n += (size_t)snprintf(text + n, sizeof text - n, "window|%" PRId64 "|%.2f|%.2f|%.3f\n", past[i].time / 1000,
                                  past[i].window, past[i].threshold, past[i].rtt_ms);
            if (n > sizeof text - 100 || i + 1 == most) {
                say(text);
                n = 0;
            }
        }
        return NULL;
    }
    if (count == 3 && !strcmp(word[0], "remove"))
        return mcf_traffic_remove(traffic, device, word[2]);
    if (count >= 3 && !strcmp(word[0], "listen")) {
        mcf_listener l = {.device = device};
        const char *wrong = mcf_listener_read(&l, word + 2, count - 2);
        char name[16];
        snprintf(name, sizeof name, "%s/%u", l.tcp ? "tcp" : "udp", l.port);
        if (!wrong && mcf_relay_has(relay, device, name))
            wrong = "it already forwards that port";
        return wrong ? wrong : mcf_traffic_add_listener(traffic, &l);
    }
    if (count >= 3 && !strcmp(word[0], "send")) {
        mcf_flow s = {.device = device};
        const char *wrong = mcf_flow_read(&s, word + 2, count - 2);
        if (!wrong)
            wrong = mcf_flow_problem(topology, &s);
        return wrong ? wrong : mcf_traffic_add_stream(traffic, &s, mcf_clock_ns());
    }
    return "unknown request";
}

/* --- Egress costs ------------------------------------------------------------------ */

/* egress, egress|set|client.int1|server|0.09, egress|remove|client.int1|server, or egress|clear. */
static const char *egress_request(char **word, int count)
{
    mcf_book *book = mcf_fabric_egress(fabric);
    if (count == 0) {
        char line[256];
        mcf_egress_status e;
        snprintf(line, sizeof line, "currency|%s\n", topology->currency);
        say(line);
        for (int i = 0; mcf_book_rule(book, i, &e); i++) {
            const mcf_iface *x = &topology->ifaces[e.set.iface];
            snprintf(line, sizeof line, "egress|%s.%s|%s|%.10g|%" PRIu64 "|%.9f\n", topology->devices[x->device].name, x->name,
                     e.set.to, e.set.price, e.bytes, e.cost);
            say(line);
        }
        for (int a = 0; a < topology->iface_count; a++)
            for (int b = -1; is_region(a) && b < topology->iface_count; b++) {
                if (b >= 0 && topology->ifaces[a].device != topology->ifaces[b].device)
                    continue;
                const mcf_region_cost *c = mcf_book_region(book, topology->ifaces[a].region,
                                                           b < 0 ? topology->region_count : topology->ifaces[b].region);
                snprintf(line, sizeof line, "region|%s|%s|%.10g|%" PRIu64 "|%.9f\n", region_of(a), b < 0 ? "internet" : region_of(b),
                         c->price, c->bytes, c->cost);
                if (c->priced)
                    say(line);
            }
        return NULL;
    }
    if (count == 4 && !strcmp(word[0], "set") && mcf_topology_region(topology, word[1]) >= 0) {
        const int a = mcf_topology_region(topology, word[1]), b = mcf_topology_region(topology, word[2]);
        double price;
        if (!mcf_region_price(topology, word[1], word[2]))
            return "those are not two regions of one backbone, or a region and 'internet'";
        if (!mcf_price_read(word[3], &price))
            return "the price for each GB must be a number such as 0.09";
        mcf_region_cost *c = mcf_book_region(book, topology->ifaces[a].region, b < 0 ? topology->region_count : topology->ifaces[b].region);
        c->price = price;
        c->priced = 1;
        return NULL;
    }
    if (count == 1 && !strcmp(word[0], "clear")) {
        mcf_book_clear(book);
        return NULL;
    }
    if (count == 4 && !strcmp(word[0], "set")) {
        mcf_egress e;
        const char *wrong = mcf_egress_read(topology, &e, word + 1, 3);
        return wrong ? wrong : mcf_book_set(book, &e);
    }
    if (count == 3 && !strcmp(word[0], "remove"))
        return mcf_book_remove(book, mcf_topology_find(topology, word[1]), word[2]);
    return "unknown request";
}

/* Turns a device off or on. */
static const char *power(const char *name, const char *how)
{
    const int device = find_device(name), on = !strcmp(how, "on");
    if (device < 0)
        return "there is no device of that name";
    if (topology->devices[device].type == MCF_HOST)
        return "a host is its virtual machine, which has its own power; or take its link down";
    if (!on && strcmp(how, "off") != 0)
        return "a device can only be turned 'on' or 'off'";
    mcf_fabric_power(fabric, device, on, mcf_clock_ns());
    return NULL;
}

/* --- Timed events ----------------------------------------------------------- */

/* events, events|start, events|stop, events|add|10s|link|r1.int2|down, or events|remove|3. */
static const char *events_request(char **word, int count)
{
    static const char *const states[] = {"off", "running", "done"}, *const progress[] = {"waiting", "done", "failed", "late"};
    const int64_t now = mcf_clock_ns();
    if (count == 0) {
        char line[512];
        int64_t elapsed, when;
        const mcf_schedule_state state = mcf_schedule_now(schedule, now, &elapsed);
        const int reroutes = mcf_fabric_rerouted(fabric, &when);
        snprintf(line, sizeof line, "events|%s|%" PRId64 "|%d|%" PRId64 "\n", states[state], elapsed / 1000000, reroutes,
                 reroutes ? (now - when) / 1000000 : -1);
        say(line);
        mcf_event_status e;
        for (int i = 0; mcf_schedule_event(schedule, i, &e); i++) {
            snprintf(line, sizeof line, "event|%d|%" PRId64 "|%s|%s|%s\n", e.id, e.set.at_ms, progress[e.state], e.note, e.set.what);
            say(line);
        }
        return NULL;
    }
    if (count == 1 && !strcmp(word[0], "start"))
        return mcf_schedule_start(schedule, now);
    if (count == 1 && !strcmp(word[0], "stop")) {
        mcf_schedule_stop(schedule, now);
        return NULL;
    }
    if (count >= 3 && !strcmp(word[0], "add")) {
        mcf_event e;
        const char *wrong = mcf_event_read(topology, &e, word + 1, count - 1);
        return wrong ? wrong : mcf_schedule_add(schedule, &e, now);
    }
    if (count == 2 && !strcmp(word[0], "remove"))
        return mcf_schedule_remove(schedule, atoi(word[1]));
    return "unknown request";
}

static const char *load_replay(void) { return mcf_replay_load(replay, mcf_recording_read("replay.rtt")); }

/* Measured delays that are replayed. */
static const char *replay_request(char **word, int count)
{
    const int64_t now = mcf_clock_ns();
    if (count == 0) {
        const mcf_replay_status s = mcf_replay_now(replay, now);
        const int64_t times[5] = {s.first, s.last, s.from, s.to, s.minutes};
        char line[256], text[5][MCF_REPLAY_TIME];
        for (int i = 0; i < 5; i++)
            mcf_replay_time(text[i], times[i]);
        snprintf(line, sizeof line, "replay|%s|%s|%s|%s|%s|%" PRId64 "|%d|%d|%s|%" PRId64 "|%d|%d\n", mcf_replay_names[s.state], text[0], text[1],
                 text[2], text[3], s.hour_ms, s.step, s.steps, text[4], s.since_ms, s.pairs, s.missing);
        say(line);
        return NULL;
    }
    if (count == 4 && !strcmp(word[0], "start")) {
        const int64_t from = word[1][0] ? mcf_replay_minutes(word[1]) : MCF_NO_TIME, to = word[2][0] ? mcf_replay_minutes(word[2]) : MCF_NO_TIME;
        if ((word[1][0] && from == MCF_NO_TIME) || (word[2][0] && to == MCF_NO_TIME))
            return "write a time like 20250202-0500";
        return mcf_replay_start(replay, from, to, strtoll(word[3], NULL, 10), now);
    }
    if (count == 2 && !strcmp(word[0], "jump")) {
        const int64_t to = mcf_replay_minutes(word[1]);
        return to == MCF_NO_TIME ? "write a time like 20250202-0500" : mcf_replay_jump(replay, to, now);
    }
    if (count != 1)
        return "unknown request";
    if (!strcmp(word[0], "load"))
        return load_replay();
    if (!strcmp(word[0], "pause") || !strcmp(word[0], "continue"))
        return mcf_replay_pause(replay, word[0][0] == 'p', now);
    if (strcmp(word[0], "stop") != 0)
        return "unknown request";
    mcf_replay_stop(replay);
    return NULL;
}

/* Carries out a request, returning what was wrong with it or NULL. */
static const char *obey(char **word, int count)
{
    if (count == 1 && !strcmp(word[0], "status")) {
        say_status();
    } else if (count == 1 && !strcmp(word[0], "links")) {
        say_links();
    } else if (count == 1 && !strcmp(word[0], "stop")) {
        stopping = 1;
    } else if (count >= 2 && !strcmp(word[0], "link")) {
        int i = mcf_topology_find(topology, word[1]);
        if (i < 0 || topology->ifaces[i].link < 0)
            return "there is no link at that interface";
        const mcf_link *link = &topology->links[topology->ifaces[i].link];
        mcf_pipe *pipes[2] = {mcf_fabric_link(fabric, link->a), mcf_fabric_link(fabric, link->b)};
        const mcf_link_settings *original[2] = {&link->settings, &link->settings};
        return change(pipes, original, word + 2, count - 2);
    } else if (count >= 3 && !strcmp(word[0], "path")) {
        int a = mcf_topology_region(topology, word[1]), b = mcf_topology_region(topology, word[2]);
        if (a < 0 || b < 0 || a == b || topology->ifaces[a].device != topology->ifaces[b].device)
            return "those are not two regions of one backbone";
        mcf_pipe *pipes[2] = {mcf_fabric_path(fabric, a, b), mcf_fabric_path(fabric, b, a)};
        int x = topology->ifaces[a].region, y = topology->ifaces[b].region;
        const mcf_link_settings *original[2] = {&topology->paths[x][y].settings,
                                                &topology->paths[y][x].settings};
        return change(pipes, original, word + 3, count - 3);
    } else if (count >= 3 && !strcmp(word[0], "oneway")) {
        int a = mcf_topology_region(topology, word[1]), b = mcf_topology_region(topology, word[2]);
        if (a < 0 || b < 0 || a == b || topology->ifaces[a].device != topology->ifaces[b].device)
            return "those are not two regions of one backbone";
        mcf_pipe *pipes[2] = {mcf_fabric_path(fabric, a, b), mcf_fabric_path(fabric, a, b)};
        const mcf_link_settings *settings = &topology->paths[topology->ifaces[a].region][topology->ifaces[b].region].settings;
        const mcf_link_settings *original[2] = {settings, settings};
        return change(pipes, original, word + 3, count - 3);
    } else if (count == 3 && !strcmp(word[0], "power")) {
        return power(word[1], word[2]);
    } else if (!strcmp(word[0], "events")) {
        return events_request(word + 1, count - 1);
    } else if (!strcmp(word[0], "replay")) {
        return replay_request(word + 1, count - 1);
    } else if (count == 1 && !strcmp(word[0], "keep")) {
        say_kept();
    } else if (!strcmp(word[0], "firewall")) {
        return firewall_request(word + 1, count - 1);
    } else if (!strcmp(word[0], "route")) {
        return route_request(word + 1, count - 1);
    } else if (!strcmp(word[0], "egress")) {
        return egress_request(word + 1, count - 1);
    } else if (!strcmp(word[0], "traffic")) {
        return traffic_request(word + 1, count - 1);
    } else if (count == 4 && !strcmp(word[0], "probe")) {
        return start_probe(word[1], word[2], word[3], NULL);
    } else if (count == 4 && !strcmp(word[0], "tcp")) {
        return start_probe(word[1], word[2], "64", word[3]);
    } else if (count == 2 && (!strcmp(word[0], "arp") || !strcmp(word[0], "macs"))) {
        return say_learned(word[1], word[0][0] == 'a');
    } else if (count == 2 && !strcmp(word[0], "routes")) {
        return say_routes(word[1]);
    } else if ((count == 2 || count == 3) && !strcmp(word[0], "ssh")) {
        return open_door(word[1], count == 3 ? word[2] : NULL);
    } else if (count == 2 && !strcmp(word[0], "forget")) {
        int device = find_device(word[1]);
        if (device < 0 || topology->devices[device].type == MCF_HOST)
            return "there is no router, switch or test host of that name";
        mcf_fabric_forget(fabric, device);
    } else if (count >= 2 && !strcmp(word[0], "capture")) {
        int i = mcf_topology_find(topology, word[1]);
        if (i < 0 || topology->ifaces[i].link < 0)
            return "there is no link at that interface";
        if (count >= 3)
            return start_capture(i, word[2], count > 3 ? strtoull(word[3], NULL, 10) : 0);
        for (int k = 0; k < MAX_CAPTURES; k++)
            if (captures[k].file && captures[k].iface == i) {
                char line[64];
                snprintf(line, sizeof line, "captured|%" PRIu64 "\n", captures[k].frames);
                end_capture(&captures[k]);
                say(line);
                return NULL;
            }
        return "that interface is not being captured";
    } else {
        return "unknown request";
    }
    return NULL;
}

/* Does what an event says. */
static const char *act(void *context, const char *what)
{
    char text[sizeof ((mcf_event *)0)->what], *word[MAX_WORDS], *s = text;
    int count = 0;
    (void)context;
    snprintf(text, sizeof text, "%s", what);
    while (s && count < MAX_WORDS) {
        word[count++] = s;
        if ((s = strchr(s, '|')) != NULL)
            *s++ = '\0';
    }
    return s ? "the event is too long" : obey(word, count);
}

static void end_visit(void)
{
    mcf_net_close(visitor);
    visitor = MCF_NO_SOCKET;
    probing = 0;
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
        char *word[MAX_WORDS], *s = request, answer[256];
        int count = 0;
        while (s && count < MAX_WORDS) {
            word[count++] = s;
            if ((s = strchr(s, '|')) != NULL)
                *s++ = '\0';
        }
        const char *error = s ? "the request is too long" : obey(word, count);
        if (error) {
            snprintf(answer, sizeof answer, "error|%s\n", error);
            say(answer);
        }
    }
    if (!probing)
        end_visit();
}

/* How long to wait for frames, given that a delayed one may be due sooner.
 * The last part is spent checking repeatedly, because waits are not precise. */
static int wait_ms(int most)
{
    static int precise;
    int64_t next = mcf_fabric_next(fabric), event = mcf_schedule_next(schedule);
    if (event < next)
        next = event;
    if (mcf_replay_next(replay) < next)
        next = mcf_replay_next(replay);
    if (next == INT64_MAX)
        return most;
    if (!precise) {
        mcf_precise_waits();
        precise = 1;
    }
    int64_t ms = (next - mcf_clock_ns()) / 1000000 - 1;
    return ms < 0 ? 0 : ms < most ? (int)ms : most;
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
        fds[count].events = probing ? 0 : POLLIN;
        fds[count++].revents = 0;
        for (int d = 0; d < topology->device_count; d++)
            if (nats[d])
                mcf_nat_before_poll(nats[d], fds, &count, MAX_FDS, &timeout);
        for (int i = 0; i < port_count; i++)
            if (ports[i].door)
                mcf_nat_before_poll(ports[i].door, fds, &count, MAX_FDS, &timeout);

        int n = mcf_net_poll(fds, (unsigned)count, wait_ms(timeout));
        for (int d = 0; d < topology->device_count; d++)
            if (nats[d])
                mcf_nat_after_poll(nats[d], fds, n < 0);
        for (int i = 0; i < port_count; i++)
            if (ports[i].door)
                mcf_nat_after_poll(ports[i].door, fds, n < 0);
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
            mcf_fabric_tick(fabric, now * 1000000);
            for (int i = 0; i < port_count; i++)
                if (ports[i].door_port)
                    update_door(&ports[i]);
            flush_captures();
            next_tick = now + TICK_MS;
        }
        for (int64_t due; (due = mcf_schedule_next(schedule)) <= mcf_clock_ns();) {
            mcf_fabric_run(fabric, due); /* what came before it is still as before */
            mcf_schedule_run(schedule, mcf_clock_ns());
        }
        for (int64_t due; (due = mcf_replay_next(replay)) <= mcf_clock_ns();) {
            mcf_fabric_run(fabric, due);
            mcf_replay_run(replay, due);
        }
        mcf_fabric_run(fabric, mcf_clock_ns());
        for (int i = 0; i < port_count; i++)
            transmit(&ports[i]);
        if (probing) {
            if (n > 0 && fds[control_fd].revents)
                end_visit(); /* it left */
            else
                finish_probe();
        } else if (n > 0 && fds[control_fd].revents) {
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
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, on_frame};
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
    uint64_t seed = 0;
    mcf_random(&seed, sizeof seed);
    fabric = mcf_fabric_new(topology, &callbacks, NULL, mcf_nat_dns(nat_network), seed);
    schedule = fabric ? mcf_schedule_new(topology, fabric, act, NULL) : NULL;
    replay = fabric ? mcf_replay_new(topology, fabric) : NULL;
    int ok = schedule != NULL && replay != NULL;
    if (ok && mcf_exists("replay.rtt"))
        load_replay(); /* it may be of no use to a network that was changed */
    for (int i = 0; ok && i < topology->iface_count; i++) {
        int device = topology->ifaces[i].device;
        if (topology->ifaces[i].nat && !nats[device] &&
            !(nats[device] = mcf_nat_new(nat_network, device, from_internet, NULL))) {
            fprintf(stderr, "cannot start internet access\n");
            ok = 0;
        }
    }
    if (ok && open_sockets()) {
        if (topology->events_at_start)
            mcf_schedule_start(schedule, mcf_clock_ns());
        run();
        result = 0;
    }
    for (int i = 0; i < MAX_CAPTURES; i++)
        if (captures[i].file)
            end_capture(&captures[i]);
    if (visitor != MCF_NO_SOCKET)
        end_visit();
    for (int i = 0; i < port_count; i++) {
        if (ports[i].peer != MCF_NO_SOCKET)
            unplug(&ports[i]);
        close_door(&ports[i]);
        mcf_net_close(ports[i].listener);
        mcf_remove_file(ports[i].path);
    }
    for (int d = 0; d < topology->device_count; d++)
        mcf_nat_free(nats[d]);
    mcf_schedule_free(schedule);
    mcf_replay_free(replay);
    mcf_fabric_free(fabric);
    free(topology);
    /* Last, because the network may be started again as soon as this is gone. */
    if (control != MCF_NO_SOCKET) {
        mcf_remove_file("control.sock");
        mcf_net_close(control);
    }
    mcf_net_stop();
    return result;
}
