/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Firewalls: single packets given to one, and then a network with a router that has rules. */
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"

enum { MS = 1000000, FIN = 1, SYN = 2, RST = 4, ACK = 16,
       PC = 0x0A00010A, VM = 0x0A000114, WEB = 0x0A00020A, FAR = 0x0A00030A, NET = 0x08080808, R1 = 0x0A000101, R1B = 0x0A000201 };

static mcf_topology *t;
static mcf_firewall *w;
static mcf_fabric *f;
static int64_t now;

static const char network[] =
    "[global]\nversion=1\nreroute=0ms\n[routers]\nr1|R\n-iface|a|address=10.0.1.1/24|dhcp=server\n-iface|b|address=10.0.2.1/24\n-iface|w|nat\n"
    "-rule|allow|any|web|tcp/80\n-rule|block|vm|any|any\n-rule|allow|10.0.1.0/24|any|any\n-otherwise|block\n"
    "r2|R\n-iface|a|address=10.0.2.2/24\n-iface|b|address=10.0.3.1/24\n"
    "[hosts]\nvm|V\n-iface|int1\n"
    "[test-hosts]\npc|P\n-iface|int1|address=10.0.1.10/24\n-send|get|web|tcp|port=80|total=1mb\n"
    "web|W\n-iface|int1|address=10.0.2.10/24|gateway=10.0.2.1\n-listen|tcp|80|start=auto\n-listen|udp|53|start=auto\n"
    "far|F\n-iface|int1|address=10.0.3.10/24\n"
    "[switches]\ns|S\n-iface|intX\ns2|S\n-iface|intX\n"
    "[links]\nr1.a|s.intX\npc.int1|s.intX\nvm.int1|s.intX\nr1.b|s2.intX\nweb.int1|s2.intX\nr2.a|s2.intX\nr2.b|far.int1\n";

/* --- Single packets ----------------------------------------------------------- */

static uint32_t vm_address = VM;
static int find(void *context, const char *name, mcf_ip6 out[MCF_RULE_ADDRESSES])
{
    const uint32_t ip = !strcmp(name, "web") ? WEB : vm_address;
    (void)context;
    out[0] = mcf_ip6_from_ip(ip);
    return ip != 0;
}
static int in_lab(void *context, const mcf_ip6 *ip) { uint32_t four; (void)context; return mcf_ip6_is_ip(ip, &four) && four >> 24 == 10; }

static uint8_t packet[MCF_ETH + 200];
static size_t length;
static uint8_t *make(int protocol, uint32_t from, unsigned from_port, uint32_t to, unsigned to_port, int flags)
{
    static const uint8_t mac[6] = {2};
    uint8_t *l4 = packet + MCF_ETH + MCF_IP_HEADER;
    memset(packet, 0, sizeof packet);
    if (protocol == MCF_ICMP) {
        l4[0] = (uint8_t)flags; /* its type */
        mcf_put16(l4 + 4, from_port);
    } else {
        mcf_put16(l4, from_port);
        mcf_put16(l4 + 2, to_port);
        l4[12] = 5 << 4;
        l4[13] = (uint8_t)flags;
    }
    mcf_ip_header(packet, mac, mac, (uint8_t)protocol, from, to, 40);
    length = MCF_ETH + MCF_IP_HEADER + 40;
    return packet;
}

static int passes(int protocol, uint32_t from, unsigned from_port, uint32_t to, unsigned to_port, int flags)
{
    return mcf_firewall_judge(w, 0, make(protocol, from, from_port, to, to_port, flags), length, now) == MCF_ALLOW;
}

/* An error of this type from a router on the way, about a packet of these. */
static int hears(int type, uint32_t from, int protocol, uint32_t a, unsigned a_port, uint32_t b, unsigned b_port)
{
    uint8_t quoted[28];
    memcpy(quoted, make(protocol, a, a_port, b, b_port, protocol == MCF_ICMP ? 8 : SYN) + MCF_ETH, sizeof quoted);
    make(MCF_ICMP, from, 0, a, 0, type);
    memcpy(packet + MCF_ETH + MCF_IP_HEADER + 8, quoted, sizeof quoted);
    return mcf_firewall_judge(w, 0, packet, length, now) == MCF_ALLOW;
}

static const char *rule(const char *how, int at, const char *verdict, const char *from, const char *to, const char *what)
{
    char a[4][60], *field[4] = {a[0], a[1], a[2], a[3]};
    const char *const words[4] = {verdict, from, to, what};
    mcf_rule r;
    for (int i = 0; i < 4; i++)
        snprintf(a[i], sizeof a[i], "%s", words[i]);
    const char *wrong = mcf_rule_read(t, &r, 0, field, 4);
    return wrong ? wrong : how[0] == 'a' ? mcf_firewall_add(w, &r, at) : mcf_firewall_change(w, &r, at);
}

static uint64_t packets_of(int at)
{
    mcf_rule_status s = {0};
    CHECK(mcf_firewall_rule(w, 0, at, &s));
    return s.packets;
}

static void test_packets(void)
{
    uint64_t rest;
    /* The first rule that fits counts, and answers pass. */
    CHECK(!passes(MCF_TCP, WEB, 80, NET, 4000, ACK)); /* an answer to nothing */
    CHECK(passes(MCF_TCP, NET, 4000, WEB, 80, SYN) && passes(MCF_TCP, WEB, 80, NET, 4000, SYN | ACK) && passes(MCF_TCP, NET, 4000, WEB, 80, ACK));
    CHECK(!passes(MCF_TCP, WEB, 80, NET, 4001, SYN | ACK) && !passes(MCF_TCP, WEB, 81, NET, 4000, ACK) && !passes(MCF_TCP, WEB, 80, FAR, 4000, ACK));
    CHECK(!passes(MCF_TCP, NET, 4000, WEB, 81, SYN) && !passes(MCF_UDP, NET, 4000, WEB, 80, 0) && !passes(MCF_ICMP, NET, 7, WEB, 0, 8));
    CHECK(passes(MCF_TCP, VM, 5, WEB, 80, SYN) && !passes(MCF_TCP, VM, 5, WEB, 22, SYN) && passes(MCF_TCP, PC, 5, WEB, 22, SYN));
    CHECK(passes(MCF_ICMP, PC, 7, NET, 0, 8) && passes(MCF_ICMP, NET, 7, PC, 0, 0) && !passes(MCF_ICMP, NET, 8, PC, 0, 0));
    CHECK(packets_of(1) == 4 && packets_of(2) == 1 && packets_of(3) == 3 && mcf_firewall_rest(w, 0, &rest) == MCF_BLOCK && rest == 8);

    /* Errors about what may pass, but no others. */
    CHECK(hears(11, FAR, MCF_TCP, NET, 4000, WEB, 80) && hears(3, FAR, MCF_ICMP, PC, 7, NET, 0));
    CHECK(!hears(11, FAR, MCF_TCP, NET, 4999, WEB, 80) && !hears(3, FAR, MCF_ICMP, NET, 9, PC, 0) && !hears(5, FAR, MCF_TCP, NET, 4000, WEB, 80));

    /* What began before goes on when the rules change, if it is still allowed, whoever sends next. */
    CHECK(!rule("add", 1, "block", "any", "any", "udp/5000-5010"));
    CHECK(passes(MCF_TCP, WEB, 80, NET, 4000, ACK));
    CHECK(!rule("change", 2, "allow", "any", "web", "tcp/443") && !passes(MCF_TCP, WEB, 80, NET, 4000, ACK) && !passes(MCF_TCP, NET, 4000, WEB, 80, ACK));
    CHECK(passes(MCF_TCP, NET, 4000, WEB, 443, SYN));
    CHECK(!passes(MCF_UDP, PC, 1, NET, 5000, 0) && !passes(MCF_UDP, PC, 1, NET, 5010, 0) && passes(MCF_UDP, PC, 1, NET, 5011, 0) && passes(MCF_UDP, PC, 1, NET, 4999, 0));

    /* Moving and removing. */
    mcf_rule_status s;
    CHECK(!mcf_firewall_move(w, 0, 4, 1) && mcf_firewall_rule(w, 0, 1, &s) && !strcmp(s.set.from, "10.0.1.0/24") && passes(MCF_UDP, VM, 1, NET, 5000, 0));
    CHECK(!mcf_firewall_move(w, 0, 1, 4) && mcf_firewall_rule(w, 0, 4, &s) && !strcmp(s.set.from, "10.0.1.0/24") && !passes(MCF_UDP, VM, 1, NET, 5000, 0));
    CHECK(mcf_firewall_move(w, 0, 5, 1) && mcf_firewall_move(w, 0, 1, 5) && mcf_firewall_remove(w, 0, 5) && mcf_firewall_remove(w, 0, 0) && rule("add", 6, "allow", "any", "any", "any"));
    CHECK(!mcf_firewall_remove(w, 0, 1) && !mcf_firewall_rule(w, 0, 4, &s) && !mcf_firewall_rule(w, 1, 1, &s));
    CHECK(mcf_firewall_judge(w, 1, make(MCF_UDP, NET, 1, PC, 1, 0), length, now) == MCF_ALLOW); /* another router */

    /* The internet, another address of a VM, and rejecting. */
    CHECK(!rule("add", 1, "reject", "10.0.1.0/24", "internet", "tcp/25"));
    CHECK(mcf_firewall_judge(w, 0, make(MCF_TCP, PC, 1, NET, 25, SYN), length, now) == MCF_REJECT && passes(MCF_TCP, PC, 1, FAR, 25, SYN));
    CHECK(!passes(MCF_ICMP, VM, 1, FAR, 0, 8) && passes(MCF_ICMP, VM + 1, 1, FAR, 0, 8));
    vm_address = VM + 1;
    mcf_firewall_refresh(w);
    CHECK(passes(MCF_ICMP, VM, 2, FAR, 0, 8) && !passes(MCF_ICMP, VM + 1, 2, FAR, 0, 8));
    vm_address = 0; /* it has none */
    mcf_firewall_refresh(w);
    CHECK(passes(MCF_ICMP, VM + 1, 3, FAR, 0, 8));

    /* Memories end: soon after a connection is closed, and later if nothing comes. */
    CHECK(passes(MCF_TCP, PC, 90, NET, 80, SYN) && passes(MCF_TCP, NET, 80, PC, 90, SYN | ACK) && passes(MCF_TCP, PC, 90, NET, 80, FIN | ACK));
    now += 100000;
    CHECK(passes(MCF_TCP, NET, 80, PC, 90, ACK) && passes(MCF_TCP, NET, 80, PC, 90, FIN | ACK) && passes(MCF_TCP, PC, 90, NET, 80, ACK));
    now += 31000;
    CHECK(!passes(MCF_TCP, NET, 80, PC, 90, ACK));
    CHECK(passes(MCF_TCP, PC, 90, NET, 80, SYN) && passes(MCF_TCP, NET, 80, PC, 90, RST) && passes(MCF_TCP, PC, 90, NET, 80, SYN));
    now += 31000; /* the ports were used again, so it is not over */
    CHECK(passes(MCF_TCP, NET, 80, PC, 90, ACK));
    now += 3000000;
    CHECK(passes(MCF_TCP, NET, 80, PC, 90, ACK));
    now += 3600000;
    CHECK(!passes(MCF_TCP, NET, 80, PC, 90, ACK));
    CHECK(passes(MCF_UDP, PC, 90, NET, 80, 0));
    now += 119000;
    CHECK(passes(MCF_UDP, NET, 80, PC, 90, 0));
    now += 121000;
    CHECK(!passes(MCF_UDP, NET, 80, PC, 90, 0));

    /* Split packets: later pieces go the way of the first, in whatever order others come. */
    CHECK(!rule("add", 1, "allow", "any", "web", "udp/53") && !rule("add", 2, "block", "any", "web", "udp"));
    for (int port = 53; port < 55; port++) {
        make(MCF_UDP, PC, 1, WEB, (unsigned)port, 0);
        mcf_put16(packet + 18, (uint32_t)port);
        mcf_put16(packet + 20, 0x2000);
        CHECK((mcf_firewall_judge(w, 0, packet, length, now) == MCF_ALLOW) == (port == 53));
    }
    for (int port = 53; port < 56; port++) {
        make(MCF_UDP, PC, 1, WEB, 53, 0); /* where the ports would be is only data */
        mcf_put16(packet + 18, (uint32_t)port);
        mcf_put16(packet + 20, 0x0005);
        CHECK((mcf_firewall_judge(w, 0, packet, length, now) == MCF_ALLOW) == (port == 53));
    }

    /* Also when another router has had the first meanwhile. */
    for (int router = 0; router < 2; router++) {
        make(MCF_UDP, PC, 1, WEB, 53, 0);
        mcf_put16(packet + 18, 77);
        mcf_put16(packet + 20, 0x2000);
        CHECK(mcf_firewall_judge(w, router, packet, length, now) == MCF_ALLOW);
    }
    mcf_put16(packet + 20, 0x0005);
    CHECK(mcf_firewall_judge(w, 0, packet, length, now) == MCF_ALLOW);

    /* What the router sends itself is answered. */
    mcf_firewall_otherwise(w, 0, MCF_BLOCK);
    CHECK(!passes(MCF_ICMP, FAR, 5, R1B, 0, 0));
    mcf_firewall_sent(w, 0, make(MCF_ICMP, R1B, 5, FAR, 0, 8), length, now);
    CHECK(passes(MCF_ICMP, FAR, 5, R1B, 0, 0) && !passes(MCF_ICMP, FAR, 6, R1B, 0, 0));

    /* Damaged headers, and many more connections than it can remember. */
    for (int n = 20; n < 60; n++)
        for (int header = 0; header < 16; header++) {
            make(MCF_ICMP, PC, 1, WEB, 1, 3);
            packet[14] = (uint8_t)(0x40 | header);
            packet[MCF_ETH + MCF_IP_HEADER + 8] = (uint8_t)(0x40 | (n & 15));
            if (header >= 5 && header * 4 <= n)
                mcf_firewall_judge(w, 0, packet, MCF_ETH + (size_t)n, now);
        }
    for (unsigned i = 0; i < 200000; i++)
        CHECK(passes(MCF_TCP, PC + (i >> 16), i & 0xFFFF, NET, 80, SYN) && passes(MCF_TCP, NET, 80, PC + (i >> 16), i & 0xFFFF, SYN | ACK));
}

/* --- A network ---------------------------------------------------------------- */

static uint8_t arrived[MCF_ETH_MAX], outside[MCF_ETH_MAX];
static size_t arrived_length, outside_length;
static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context, (void)iface;
    if (mcf_get16(frame + 12) == MCF_TYPE_IP)
        memcpy(arrived, frame, arrived_length = n);
}
static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context, (void)device;
    memcpy(outside, frame, outside_length = n);
}

static void wait_for(int ms)
{
    for (int i = 0; i < ms; i++) {
        mcf_fabric_run(f, now += MS);
        if (i % 200 == 0)
            mcf_fabric_tick(f, now);
    }
}

static int device(const char *name)
{
    int d = 0;
    while (d < t->device_count - 1 && strcmp(t->devices[d].name, name) != 0)
        d++;
    return d;
}

static mcf_probe probe(const char *from, uint32_t to, int ttl, int port)
{
    mcf_fabric_probe(f, device(from), to, ttl, port, now);
    wait_for(1500);
    return mcf_fabric_probe_result(f);
}

static void test_network(void)
{
    const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    f = mcf_fabric_new(t, &callbacks, NULL, 0x01010101, 1);
    if (!f)
        exit(2);
    w = mcf_fabric_firewall(f);
    CHECK(probe("pc", WEB, 64, 0).state == MCF_PROBE_REPLY && probe("web", PC, 64, 0).state == MCF_PROBE_WAITING);
    CHECK(probe("pc", FAR, 1, 0).from == R1 && probe("pc", FAR, 2, 0).from == 0x0A000202 && probe("pc", FAR, 64, 0).state == MCF_PROBE_REPLY);
    CHECK(probe("far", WEB, 64, 80).state == MCF_PROBE_WAITING); /* only the answer comes to the firewall, which knows nothing of it */
    CHECK(probe("web", R1B, 64, 0).state == MCF_PROBE_WAITING && probe("pc", R1, 64, 0).state == MCF_PROBE_REPLY); /* the router itself */
    CHECK(probe("r1", WEB, 64, 0).state == MCF_PROBE_REPLY && probe("r1", WEB, 64, 80).state == MCF_PROBE_REPLY); /* and what it asks */
    CHECK(probe("web", PC, 64, 22).state == MCF_PROBE_WAITING);
    mcf_firewall_otherwise(w, device("r1"), MCF_REJECT);
    mcf_probe r = probe("web", PC, 64, 0);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 13 && r.from == R1B);
    r = probe("web", PC, 64, 22);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 13);

    /* A whole TCP stream goes through, and stops when it is no longer allowed. */
    mcf_flow_status s;
    CHECK(!mcf_traffic_switch(mcf_fabric_traffic(f, now), device("pc"), "get", 1, now));
    wait_for(3000);
    CHECK(mcf_traffic_stream(mcf_fabric_traffic(f, now), 0, now, &s) && s.state == MCF_STREAM_DONE && s.received_bytes >= 1000000);

    /* A VM: its address is learned, DHCP always works, and it reaches only the web server. */
    static const uint8_t vm_mac[6] = {0x52, 0x54, 0, 0, 0, 1};
    const int vm = mcf_topology_find(t, "vm"), a = mcf_topology_find(t, "r1.a");
    uint8_t p[MCF_ETH + MCF_IP_HEADER + 8 + 300] = {0}, *l4 = p + MCF_ETH + MCF_IP_HEADER;
    mcf_put16(l4, 68);
    mcf_put16(l4 + 2, 67);
    mcf_put16(l4 + 4, 308);
    l4[8] = 1, l4[9] = 1, l4[10] = 6;
    memcpy(l4 + 36, vm_mac, 6);
    mcf_put32(l4 + 244, 0x63825363);
    l4[248] = 53, l4[249] = 1, l4[250] = 1, l4[251] = 255;
    mcf_ip_header(p, (const uint8_t *)"\xFF\xFF\xFF\xFF\xFF\xFF", vm_mac, MCF_UDP, 0, 0xFFFFFFFFu, 308);
    arrived_length = 0;
    mcf_fabric_from_host(f, vm, p, sizeof p, now);
    CHECK(arrived_length > 300 && mcf_get16(arrived + 34) == 67); /* an offer */
    memset(packet, 0, sizeof packet); /* it asks for the router's MAC address, which learns its own */
    memset(packet, 0xFF, 6);
    memcpy(packet + 6, vm_mac, 6);
    memcpy(packet + 12, "\x08\x06\0\1\x08\0\6\4\0\1", 10);
    memcpy(packet + 22, vm_mac, 6);
    mcf_put32(packet + 28, VM);
    mcf_put32(packet + 38, R1);
    mcf_fabric_from_host(f, vm, packet, 60, now);
    mcf_rule_status vm_rule;
    CHECK(mcf_firewall_rule(w, device("r1"), 2, &vm_rule) && !strcmp(vm_rule.set.from, "vm"));
    vm_rule.set.verdict = MCF_REJECT;
    CHECK(!mcf_firewall_change(w, &vm_rule.set, 2));
    for (int i = 0; i < 4; i++) { /* ping and web, to the web server and to the internet */
        const uint32_t to = i < 2 ? WEB : NET;
        make(i % 2 ? MCF_TCP : MCF_ICMP, VM, 9, to, 80, i % 2 ? SYN : 8);
        memcpy(packet, t->ifaces[a].mac, 6);
        memcpy(packet + 6, vm_mac, 6);
        l4 = packet + MCF_ETH + MCF_IP_HEADER;
        mcf_put16(l4 + (i % 2 ? 16 : 2), mcf_checksum(i % 2 ? mcf_sum(mcf_sum(46, packet + 26, 8), l4, 40) : mcf_sum(0, l4, 40)));
        arrived_length = outside_length = 0;
        mcf_fabric_from_host(f, vm, packet, length, now);
        wait_for(20);
        CHECK(!outside_length && arrived_length && arrived[23] == (i == 1 ? MCF_TCP : MCF_ICMP));
        if (i != 1 && arrived_length)
            CHECK(arrived[34] == 3 && arrived[35] == 13); /* told by the router */
    }

    /* The internet: answers return, and others do not get in. */
    r = probe("pc", NET, 64, 0);
    CHECK(outside_length && r.state == MCF_PROBE_WAITING);
    uint8_t back[MCF_ETH_MAX];
    const size_t n = outside_length;
    mcf_fabric_probe(f, device("pc"), NET, 64, 0, now);
    wait_for(5);
    memcpy(back, outside, n);
    mcf_put32(back + 26, NET);
    mcf_put32(back + 30, PC);
    back[34] = 0;
    mcf_put16(back + 36, 0);
    mcf_put16(back + 36, mcf_checksum(mcf_sum(0, back + 34, n - 34)));
    mcf_put16(back + 24, 0);
    mcf_put16(back + 24, mcf_checksum(mcf_sum(0, back + MCF_ETH, MCF_IP_HEADER)));
    mcf_fabric_from_internet(f, device("r1"), back, n, now);
    wait_for(5);
    CHECK(mcf_fabric_probe_result(f).state == MCF_PROBE_REPLY);
    mcf_firewall_otherwise(w, device("r1"), MCF_BLOCK);
    CHECK(!mcf_firewall_change(w, &(mcf_rule){.router = device("r1"), .verdict = MCF_BLOCK, .from = "any", .to = "internet"}, 3));
    CHECK(probe("pc", NET, 64, 0).state == MCF_PROBE_WAITING && probe("pc", WEB, 64, 0).state == MCF_PROBE_WAITING && probe("pc", WEB, 64, 80).state == MCF_PROBE_REPLY);
    mcf_fabric_free(f);
}

int main(int argc, char **argv)
{
    char path[1024];
    t = malloc(sizeof *t);
    if (!t || argc < 2)
        return 2;
    if (!mcf_topology_parse(t, network)) {
        puts(t->error);
        return 1;
    }
    w = mcf_firewall_new(t, &(mcf_firewall_callbacks){find, in_lab, NULL});
    if (!w)
        return 2;
    test_packets();
    mcf_firewall_free(w);
    now = 1000 * (int64_t)MS;
    test_network();

    /* The example: everybody reaches the web server, and only the office anything else. */
    snprintf(path, sizeof path, "%s/firewall.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    f = mcf_fabric_new(t, &(mcf_fabric_callbacks){to_host, to_internet, NULL}, NULL, 0x01010101, 1);
    const uint32_t visitor = 0xCB007132;
    CHECK(probe("visitor", WEB, 64, 80).state == MCF_PROBE_REPLY && probe("visitor", WEB, 64, 22).state == MCF_PROBE_WAITING);
    CHECK(probe("visitor", PC, 64, 0).state == MCF_PROBE_WAITING && probe("visitor", WEB, 64, 0).state == MCF_PROBE_WAITING);
    CHECK(probe("pc", visitor, 64, 0).state == MCF_PROBE_REPLY && probe("pc", WEB, 64, 22).state == MCF_PROBE_REFUSED);
    CHECK(probe("web", PC, 64, 0).state == MCF_PROBE_WAITING);
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
