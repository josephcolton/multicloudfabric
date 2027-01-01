/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Streams, listeners and forwarded ports by IPv6, with a simulated clock. */
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/ipv6.h"
#include "network/packet.h"

enum { MS = 1000000, L4 = MCF_ETH + MCF_IP6_HEADER };

static mcf_topology *t;
static mcf_fabric *f;
static int64_t now;
static uint8_t last[MCF_ETH_MAX];
static size_t last_length;
static int seen, bad; /* at the VM: IPv6 packets with ports, and those with a wrong checksum */
static const uint8_t vm_mac[6] = {0x52, 0x54, 0, 0, 0, 1};

/* The VM is on a network of its own, and 'old' has only IPv4. */
static const char network[] =
    "[global]\nversion=1\n[routers]\nr1|R\n-iface|a|address=10.0.1.1/24|address6=fd00:1::1/64\n-iface|b|address=10.0.2.1/24|address6=fd00:2::1/64\n"
    "-iface|c|address=10.0.3.1/24|address6=fd00:3::1/64|dhcp=server\n"
    "[hosts]\nvm|V\n-iface|int1\n"
    "[test-hosts]\ngen|G\n-iface|int1|address=10.0.1.10/24|address6=fd00:1::10/64\n"
    "-send|web|server|udp|ip=6|port=5353|rate=8mbps|size=986\n-send|echoes|r1.b|icmp|ip=6|rate=800kbps|size=986\n"
    "-send|t|relay|tcp|ip=6|port=8080|total=3mb\n-send|t4|relay|tcp|port=8080|total=3mb\n-send|u|relay|udp|ip=6|port=53|rate=4mbps\n"
    "-send|old|old|udp|ip=6\n-send|tovm|vm|udp|ip=6|rate=4mbps|size=987\n-send|literal|fd00:2::20|tcp|port=80|total=1mb|rate=2mbps\n"
    "-send|far|fd00:99::1|udp\n-send|small|server|udp|port=5353|ip=6|size=84\n"
    "relay|K\n-iface|int1|address=10.0.2.10/24|address6=fd00:2::10/64\n-forward|tcp|8080|server|80\n-forward|udp|53|server|5353\n-forward|tcp|9000|fd00:2::20|80\n"
    "-forward|tcp|9001|10.0.2.20|80\n-forward|tcp|22|vm|22\n"
    "server|S\n-iface|int1|address=10.0.2.20/24|address6=fd00:2::20/64\n-listen|tcp|80|start=auto\n-listen|udp|5353|start=auto\n"
    "old|O\n-iface|int1|address=10.0.2.30/24\n-send|none|server|udp|ip=6\n"
    "[switches]\ns|S\n-iface|intX\n"
    "[links]\ngen.int1|r1.a|delay=5ms\nr1.b|s.intX\nrelay.int1|s.intX\nserver.int1|s.intX\nold.int1|s.intX\nvm.int1|r1.c\n"
    "[egress]\nrelay|server|0.02\nrelay|default|0.09\n";

static mcf_ip6 ip(const char *text)
{
    mcf_ip6 x = {{0}};
    CHECK(mcf_ip6_read(text, &x));
    return x;
}

static int is(const mcf_ip6 *x, const char *text)
{
    const mcf_ip6 y = ip(text);
    return mcf_ip6_same(x, &y);
}

static void from_vm(const uint8_t *p, size_t n) { mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, n, now); }

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context, (void)iface;
    if (n < L4 + 8 || mcf_get16(frame + 12) != MCF_TYPE_IP6)
        return;
    const mcf_ip6 mine = ip("fd00:3::99");
    if (frame[L4] == MCF_ND_WANTED && frame[20] == MCF_ICMP6 && !memcmp(frame + L4 + 8, mine.b, 16)) {
        uint8_t p[MCF_ND_LARGEST];
        const mcf_ip6 to = mcf_ip6_at(frame + MCF_IP6_SOURCE);
        from_vm(p, mcf_nd_answer(p, vm_mac, 0, &mine, frame + 6, &to));
    } else if (frame[20] == MCF_UDP || frame[20] == MCF_TCP) {
        memcpy(last, frame, n);
        last_length = n;
        seen++;
        bad += (frame[20] == MCF_UDP && !mcf_get16(frame + L4 + 6)) ||
               mcf_checksum(mcf_sum((uint32_t)(frame[20] + n - L4), frame + MCF_IP6_SOURCE, 32 + n - L4)) != 0;
    }
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context, (void)device, (void)frame, (void)n;
    CHECK(!"traffic must stay in the network");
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

static mcf_flow_status stream(const char *name)
{
    mcf_flow_status s = {0};
    for (int i = 0; mcf_traffic_stream(mcf_fabric_traffic(f, now), i, now, &s); i++)
        if (!strcmp(s.set.name, name))
            return s;
    CHECK(!"there is no such stream");
    return s;
}

static mcf_listener_status listener(unsigned port)
{
    mcf_listener_status l = {0};
    for (int i = 0; mcf_traffic_listener(mcf_fabric_traffic(f, now), i, &l); i++)
        if (l.set.port == port)
            return l;
    CHECK(!"there is no such listener");
    return l;
}

static mcf_forward_status forwarded(unsigned port)
{
    mcf_forward_status w = {0};
    for (int i = 0; mcf_relay_rule(mcf_fabric_relay(f), i, now, &w); i++)
        if (w.set.port == port)
            return w;
    CHECK(!"there is no such port");
    return w;
}

static void turn(const char *host, const char *name, int on) { CHECK(!mcf_traffic_switch(mcf_fabric_traffic(f, now), device(host), name, on, now)); }

static void begin(void)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    mcf_fabric_free(f);
    CHECK(mcf_topology_parse(t, network) || (puts(t->error), 0));
    f = mcf_fabric_new(t, &callbacks, NULL, 0xC0000203, 1);
    now = 1000 * (int64_t)MS;
    seen = bad = 0;
    wait_for(300);
}

static int near(double value, double expected) { return value >= expected * 0.99 - 1 && value <= expected * 1.01 + 1; }

static void test_streams(void)
{
    begin();
    turn("gen", "web", 1);
    turn("gen", "echoes", 1);
    wait_for(1200);
    const mcf_flow_status web = stream("web"), echoes = stream("echoes");
    CHECK(web.known && web.sent > 1000 && web.sent - web.received < 8 && web.sent_bytes == web.sent * 1000 && !web.lost && !web.note[0]);
    CHECK(near((double)web.delay_us / (double)web.received, 5000) && near((double)echoes.delay_us / (double)echoes.received, 10000));
    CHECK(echoes.sent > 100 && echoes.sent - echoes.received < 3 && !echoes.lost);
    mcf_listener_status l = listener(5353);
    CHECK(is(&l.from, "fd00:1::10") && l.packets == web.received && l.bytes == web.received_bytes);
    /* A link that takes less tells the sender. */
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "r1.b"))->settings, "mtu=1280"));
    turn("gen", "web", 0);
    mcf_flow big = stream("web").set;
    big.size = 0;
    CHECK(!mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &big, now));
    turn("gen", "web", 1);
    wait_for(1000);
    uint64_t bytes = stream("web").received_bytes, packets = stream("web").received;
    wait_for(1000);
    CHECK(stream("web").received > packets + 700 && stream("web").received_bytes - bytes == (stream("web").received - packets) * (MCF_ETH + 1280));
    /* The same on its own link. */
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "gen"))->settings, "mtu=1290"));
    turn("gen", "web", 0);
    turn("gen", "web", 1);
    wait_for(1500);
    CHECK(stream("web").received > 500 && stream("web").lost <= 10); /* those on their way when it changed */
    /* A closed port is heard of, by UDP and TCP. */
    turn("server", NULL, 0);
    turn("gen", "literal", 1);
    wait_for(500);
    CHECK(!strcmp(stream("web").note, "nothing listens at that port") && !strcmp(stream("literal").note, "nothing listens at that port"));
    turn("server", NULL, 1);
    wait_for(7000);
    CHECK(stream("literal").state == MCF_STREAM_DONE && listener(80).bytes > 1000000);
    /* The smallest packets, which just hold what a stream writes into them. */
    turn("gen", "web", 0);
    turn("gen", "small", 1);
    wait_for(1000);
    CHECK(stream("small").received > 500 && !stream("small").lost && stream("small").sent_bytes == stream("small").sent * (MCF_ETH + 84));
}

/* Where there is no address, it says so, and nothing is sent. */
static void test_without(void)
{
    begin();
    turn("gen", "old", 1);
    turn("gen", "far", 1);
    turn("old", "none", 1);
    wait_for(2000);
    CHECK(!stream("old").sent && !strcmp(stream("old").note, "the destination has no IPv6 address yet"));
    CHECK(!stream("far").sent && !strcmp(stream("far").note, "the destination is not in this network"));
    CHECK(!stream("none").sent && !strcmp(stream("none").note, "this test host has no IPv6 address"));
}

static void test_forwards(void)
{
    mcf_egress_status e;
    begin();
    /* A connection by each kind goes on by the same kind. */
    turn("gen", "t", 1);
    wait_for(8000);
    mcf_listener_status l = listener(80);
    CHECK(stream("t").state == MCF_STREAM_DONE && !stream("t").lost && l.bytes > 3000000 && is(&l.from, "fd00:2::10"));
    CHECK(forwarded(8080).bytes > 3000000 && forwarded(8080).connections == 1 && !forwarded(8080).note[0]);
    CHECK(mcf_book_rule(mcf_fabric_egress(f), 0, &e) && e.bytes > 3000000);
    turn("gen", "t4", 1);
    wait_for(8000);
    l = listener(80);
    uint32_t four = 0;
    CHECK(stream("t4").state == MCF_STREAM_DONE && mcf_ip6_is_ip(&l.from, &four) && four == 0x0A00020A);
    turn("gen", "u", 1);
    wait_for(5000);
    CHECK(stream("u").received > 1500 && !stream("u").lost && listener(5353).bytes == stream("u").received_bytes);
    turn("gen", "u", 0);
    /* An address is only for its own kind. */
    mcf_flow s = stream("t").set;
    for (int i = 0; i < 2; i++) {
        s.port = 9000 + (unsigned)i;
        CHECK(!mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &s, now));
        turn("gen", "t", 1);
        wait_for(8000);
        CHECK(i ? stream("t").state == MCF_STREAM_WAITING && !strcmp(stream("t").note, "nothing listens at that port") : stream("t").state == MCF_STREAM_DONE);
    }
    /* A smaller MTU behind it, and a closed port, are found out through it. */
    s.port = 8080;
    CHECK(!mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &s, now));
    wait_for(8000);
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "r1.b"))->settings, "mtu=1300"));
    turn("gen", "t", 0);
    turn("gen", "t", 1);
    wait_for(9000);
    CHECK(stream("t").state == MCF_STREAM_DONE);
    turn("server", NULL, 0);
    turn("gen", "t", 1);
    wait_for(1500);
    CHECK(stream("t").state == MCF_STREAM_WAITING && !strcmp(stream("t").note, "nothing listens at that port"));
}

static size_t build(uint8_t *p, const char *to, int protocol, unsigned from_port, unsigned to_port, size_t size)
{
    const mcf_ip6 from = ip("fd00:3::99"), dest = ip(to);
    memset(p, 0, L4 + size);
    mcf_ip6_wrap(p, t->ifaces[mcf_topology_find(t, "r1.c")].mac, vm_mac, protocol, &from, &dest, size);
    mcf_put16(p + L4, from_port);
    mcf_put16(p + L4 + 2, to_port);
    if (protocol == MCF_UDP)
        mcf_put16(p + L4 + 4, (uint32_t)size);
    else
        p[L4 + 12] = 0x50, p[L4 + 13] = MCF_SYN;
    mcf_put16(p + L4 + (protocol == MCF_UDP ? 6 : 16), mcf_checksum(mcf_sum((uint32_t)((size_t)protocol + size), p + MCF_IP6_SOURCE, 32 + size)));
    return L4 + size;
}

/* A VM sees whole packets with right checksums, and its own are counted. */
static void test_vm(void)
{
    uint8_t p[400];
    begin();
    turn("gen", "tovm", 1);
    wait_for(1000);
    CHECK(!stream("tovm").sent && !strcmp(stream("tovm").note, "the destination has no IPv6 address yet"));
    /* It announces its address, as a system does. */
    const mcf_ip6 mine = ip("fd00:3::99"), nobody = {{0}};
    from_vm(p, mcf_nd_answer(p, vm_mac, 0, &mine, vm_mac, &nobody));
    from_vm(p, build(p, "fd00:2::20", MCF_UDP, 1234, 5353, 18));
    wait_for(50);
    mcf_listener_status l = listener(5353);
    CHECK(l.packets == 1 && is(&l.from, "fd00:3::99"));
    wait_for(2500);
    mcf_flow_status s = stream("tovm");
    CHECK(s.sent > 500 && !s.known && !s.note[0] && s.sent - (uint64_t)seen < 8 && !bad);
    const mcf_ip6 from = mcf_ip6_at(last + MCF_IP6_SOURCE);
    CHECK(last_length == MCF_ETH + 987 && is(&from, "fd00:1::10") && mcf_get16(last + L4 + 2) == 5001 && last[MCF_IP6_HOPS] == 63);
    turn("gen", "tovm", 0);
    wait_for(100);
    /* Through the relay and back to itself: its own port is hidden behind one of the relay. */
    seen = 0;
    from_vm(p, build(p, "fd00:2::10", MCF_TCP, 4000, 22, 20));
    wait_for(50);
    const mcf_ip6 relay = mcf_ip6_at(last + MCF_IP6_SOURCE);
    CHECK(seen == 1 && !bad && is(&relay, "fd00:2::10") && mcf_get16(last + L4 + 2) == 22 && mcf_get16(last + L4) >= 20000);
    /* Damaged packets of any length do no harm. */
    for (size_t k = MCF_ETH; k < L4 + 20; k++)
        for (int i = 0; i < 4; i++) {
            size_t n = build(p, i & 1 ? "fd00:2::10" : "fd00:2::20", i & 2 ? MCF_TCP : MCF_UDP, 4000, i & 1 ? (i & 2 ? 22 : 53) : (i & 2 ? 80 : 5353), 40);
            p[k] ^= 0xFF;
            from_vm(p, n);
            mcf_put16(p + MCF_ETH + 4, (uint32_t)(k > L4 ? k - L4 : 0));
            from_vm(p, k > L4 ? k : L4);
        }
    for (size_t size = 8; size < 90; size++) /* errors about nothing, in pieces */
        for (int kind = 1; kind < 5; kind++) {
            static const uint8_t none[90];
            build(p, size & 1 ? "fd00:2::10" : "fd00:2::20", MCF_ICMP6, 0, 0, 90);
            memcpy(p + L4, none, 90);
            mcf_put16(p + MCF_ETH + 4, (uint32_t)size);
            p[L4] = (uint8_t)kind;
            p[L4 + 8] = kind & 1 ? 0x60 : 0x45;
            p[L4 + 14] = MCF_TCP;
            mcf_icmp6_sign(p, L4 + size);
            from_vm(p, L4 + size);
        }
    wait_for(100);
}

int main(void)
{
    t = malloc(sizeof *t);
    if (!t)
        return 1;
    test_streams();
    test_without();
    test_forwards();
    test_vm();
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
