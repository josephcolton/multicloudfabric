/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Forwarded ports, with a simulated clock: a client, a relay and a server behind routers. */
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"

enum { MS = 1000000 };

static mcf_topology *t;
static mcf_fabric *f;
static int64_t now;
static uint8_t last[MCF_ETH_MAX];
static size_t last_length;
static int seen;

static const char network[] =
    "[global]\nversion=1\n[routers]\nr1|R\n-iface|a|address=10.0.1.1/24\n-iface|b|address=10.0.2.1/24\n-iface|c|address=10.0.3.1/24|dhcp=server\n"
    "[hosts]\nvm|V\n-iface|int1\n"
    "[test-hosts]\ngen|G\n-iface|int1|address=10.0.1.10/24\n-send|t|relay|tcp|port=8080|total=3mb\n-send|u|relay|udp|port=53|rate=4mbps\n"
    "relay|K\n-iface|int1|address=10.0.2.10/24\n-forward|tcp|8080|server|80\n-forward|udp|53|server|5353\n-forward|tcp|9000|relay2|9001\n"
    "relay2|K\n-iface|int1|address=10.0.2.11/24\n-forward|tcp|9001|server|80\n"
    "server|S\n-iface|int1|address=10.0.2.20/24\n-listen|tcp|80|start=auto\n-listen|udp|5353|start=auto\n"
    "[switches]\ns|S\n-iface|intX\n"
    "[links]\ngen.int1|r1.a|delay=5ms\nr1.b|s.intX\nrelay.int1|s.intX\nrelay2.int1|s.intX\nserver.int1|s.intX\nvm.int1|r1.c\n"
    "[egress]\nrelay|server|0.02\nrelay|default|0.09\n";

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context, (void)iface;
    if (n < 42 || mcf_get16(frame + 12) != MCF_TYPE_IP)
        return;
    memcpy(last, frame, n);
    last_length = n;
    seen++;
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n) { (void)context, (void)device, (void)frame, (void)n; }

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

static mcf_forward_status forwarded(const char *host, unsigned port)
{
    mcf_forward_status w = {0};
    for (int i = 0; mcf_relay_rule(mcf_fabric_relay(f), i, now, &w); i++)
        if (w.set.device == device(host) && w.set.port == port)
            return w;
    CHECK(!"there is no such port");
    return w;
}

static void start(const char *name) { CHECK(!mcf_traffic_switch(mcf_fabric_traffic(f, now), device("gen"), name, 1, now)); }

static void begin(void)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    mcf_fabric_free(f);
    CHECK(mcf_topology_parse(t, network) || (puts(t->error), 0));
    f = mcf_fabric_new(t, &callbacks, NULL, 0xC0000203, 1);
    now = 1000 * (int64_t)MS;
    wait_for(300);
}

static uint64_t bytes_at(unsigned port)
{
    mcf_listener_status l;
    for (int i = 0; mcf_traffic_listener(mcf_fabric_traffic(f, now), i, &l); i++)
        if (l.set.port == port) {
            uint32_t from = 0;
            CHECK(mcf_ip6_is_none(&l.from) || (mcf_ip6_is_ip(&l.from, &from) && (from == 0x0A00020A || from == 0x0A00020B))); /* the relay seems to be the sender */
            return l.bytes;
        }
    return 0;
}

static void test_streams(void)
{
    mcf_egress_status e;
    begin();
    start("t");
    wait_for(8000);
    CHECK(stream("t").state == MCF_STREAM_DONE && bytes_at(80) > 3000000 && !stream("t").lost);
    CHECK(forwarded("relay", 8080).bytes > 3000000 && forwarded("relay", 8080).connections == 1 && !forwarded("relay", 8080).note[0]);
    /* The relay pays for what it sends on, by where that goes. */
    CHECK(mcf_book_rule(mcf_fabric_egress(f), 0, &e) && e.bytes > 3000000 && e.cost > 0.00006);
    CHECK(mcf_book_rule(mcf_fabric_egress(f), 1, &e) && e.bytes > 10000 && e.bytes < 300000); /* acknowledgments */
    start("u");
    wait_for(5000);
    const mcf_flow_status u = stream("u");
    CHECK(u.received > 1500 && u.lost < 20 && u.sent - u.received < 30 && bytes_at(5353) == u.received_bytes);
    /* Through two of them. */
    mcf_flow s = stream("t").set;
    s.port = 9000;
    CHECK(!mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &s, now));
    const uint64_t before = bytes_at(80);
    start("t");
    wait_for(8000);
    CHECK(stream("t").state == MCF_STREAM_DONE && bytes_at(80) - before > 3000000 && forwarded("relay2", 9001).bytes > 3000000);
    /* A smaller MTU behind the relay is found out through it. */
    s.port = 8080;
    CHECK(!mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &s, now));
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "relay"))->settings, "mtu=1000"));
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "r1.b"))->settings, "mtu=1000"));
    start("t");
    wait_for(9000);
    CHECK(stream("t").state == MCF_STREAM_DONE);
}

static void test_trouble(void)
{
    begin();
    /* Turned off, its port is closed. */
    CHECK(!mcf_relay_switch(mcf_fabric_relay(f), device("relay"), "tcp/8080", 0) && mcf_relay_switch(mcf_fabric_relay(f), device("relay"), "tcp/1", 0));
    start("t");
    wait_for(1500);
    CHECK(stream("t").state == MCF_STREAM_WAITING && !strcmp(stream("t").note, "nothing listens at that port"));
    CHECK(!mcf_relay_switch(mcf_fabric_relay(f), device("relay"), "tcp/8080", 1));
    wait_for(9000);
    CHECK(stream("t").state == MCF_STREAM_DONE);
    /* Nothing listens at the destination: that is heard through the relay too. */
    CHECK(!mcf_traffic_switch(mcf_fabric_traffic(f, now), device("server"), NULL, 0, now));
    start("t");
    wait_for(1500);
    CHECK(stream("t").state == MCF_STREAM_WAITING && !strcmp(stream("t").note, "nothing listens at that port"));
    /* Not out of the network. */
    mcf_forward out = {.device = device("relay"), .tcp = 1, .port = 443, .to_port = 443, .to = "1.1.1.1"};
    CHECK(!mcf_relay_add(mcf_fabric_relay(f), &out) && !strcmp(forwarded("relay", 443).note, "the destination is not in this network"));
    CHECK(!mcf_relay_remove(mcf_fabric_relay(f), device("relay"), "tcp/443") && mcf_relay_remove(mcf_fabric_relay(f), device("relay"), "tcp/443"));
}

/* What a VM sends is passed on unchanged but for its addresses, with right checksums. */
static void test_vm(void)
{
    static const uint8_t mac[6] = {0x52, 0x54, 0, 0, 0, 1};
    uint8_t p[200] = {0};
    begin();
    mcf_forward back = {.device = device("relay2"), .tcp = 0, .port = 700, .to_port = 7, .to = "vm"};
    CHECK(!mcf_relay_add(mcf_fabric_relay(f), &back) && forwarded("relay2", 700).note[0]);
    memset(p, 255, 6);
    memcpy(p + 6, mac, 6);
    mcf_put16(p + 12, MCF_TYPE_ARP);
    memcpy(p + 14, "\0\1\x08\0\6\4\0\1", 8);
    memcpy(p + 22, mac, 6);
    mcf_put32(p + 28, 0x0A000332);
    mcf_put32(p + 38, 0x0A000301);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 60, now);
    wait_for(500);
    CHECK(!forwarded("relay2", 700).note[0]);
    /* The VM sends to a port of the relay that leads back to the VM: it sees its own data. */
    for (int round = 0; round < 3; round++) {
        const size_t data = 50 + (size_t)round;
        memset(p, 0, sizeof p);
        for (size_t i = 0; i < data; i++)
            p[42 + i] = (uint8_t)(i * 7 + 1);
        mcf_put16(p + 34, 1234);
        mcf_put16(p + 36, 700);
        mcf_put16(p + 38, (uint32_t)(8 + data));
        mcf_ip_header(p, t->ifaces[mcf_topology_find(t, "r1.c")].mac, mac, MCF_UDP, 0x0A000332, 0x0A00020B, 8 + data);
        if (round) /* without a checksum too */
            mcf_put16(p + 40, mcf_checksum(mcf_sum((uint32_t)(MCF_UDP + 8 + data), p + 26, 16 + data)));
        seen = 0;
        mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 42 + data, now);
        wait_for(50);
        CHECK(seen == 1 && last_length == 42 + data && mcf_get32(last + 26) == 0x0A00020B && mcf_get16(last + 36) == 7);
        CHECK(!memcmp(last + 42, p + 42, data) && !mcf_checksum(mcf_sum(0, last + 14, 20)));
        CHECK(round ? !mcf_checksum(mcf_sum((uint32_t)(MCF_UDP + 8 + data), last + 26, 16 + data)) : !mcf_get16(last + 40));
        /* And its answer goes back to the first port, from the port that it knows. */
        const unsigned relay_port = mcf_get16(last + 34);
        memcpy(p + 42, "answer", 6);
        mcf_put16(p + 34, 7);
        mcf_put16(p + 36, relay_port);
        mcf_put16(p + 38, 8 + 6);
        mcf_put16(p + 40, 0);
        mcf_ip_header(p, t->ifaces[mcf_topology_find(t, "r1.c")].mac, mac, MCF_UDP, 0x0A000332, 0x0A00020B, 8 + 6);
        mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 60, now);
        wait_for(50);
        CHECK(seen == 2 && mcf_get16(last + 34) == 700 && mcf_get16(last + 36) == 1234 && !memcmp(last + 42, "answer", 6));
    }
    /* Damaged and strange packets do no harm. */
    srand(1);
    for (int i = 0; i < 20000; i++) {
        for (size_t k = 14; k < sizeof p; k++)
            p[k] = (uint8_t)rand();
        const int protocol = i % 3 == 0 ? MCF_ICMP : i % 3 == 1 ? MCF_TCP : MCF_UDP;
        const size_t length = 1 + (size_t)rand() % 150;
        if (protocol == MCF_ICMP) {
            p[34] = 3, p[42] = 0x45, p[51] = MCF_TCP;
            mcf_put32(p + 54, 0x0A00020B);
            mcf_put16(p + 62, 20000 + (uint32_t)rand() % 4096);
            mcf_put16(p + 36, 0);
            mcf_put16(p + 36, mcf_checksum(mcf_sum(0, p + 34, length)));
        }
        mcf_put16(p + 36, protocol == MCF_ICMP ? mcf_get16(p + 36) : i % 2 ? 700 : 20000 + (uint32_t)rand() % 4096);
        mcf_ip_header(p, t->ifaces[mcf_topology_find(t, "r1.c")].mac, mac, (uint8_t)protocol, 0x0A000332, 0x0A00020B, length);
        mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 34 + length, now);
    }
    wait_for(100);
}

static void test_reading(void)
{
    static const char *const wrong[][2] = {
        {"-forward|tcp|80|server", "write a forwarded port"}, {"-forward|icmp|80|server|80", "write a forwarded port"}, {"-forward|tcp|0|server|80", "from 1 to 65535"},
        {"-forward|tcp|80|nobody|80", "no such device"}, {"-forward|tcp|80|relay|80", "the device itself"},
        {"-forward|tcp|8080|server|80", "already forwards"}, {"-listen|tcp|8080", "already listens"}};
    char text[4096];
    const char *at = strstr(network, "-forward|udp|53");
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        snprintf(text, sizeof text, "%.*s%s\n%s", (int)(at - network), network, wrong[i][0], at);
        CHECK(!mcf_topology_parse(t, text) && strstr(t->error, wrong[i][1]) && strstr(t->error, "line "));
    }
}

int main(void)
{
    t = malloc(sizeof *t);
    if (!t)
        return 1;
    test_streams();
    test_trouble();
    test_vm();
    mcf_fabric_free(f);
    test_reading();
    free(t);
    FINISH();
}
