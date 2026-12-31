/* SPDX-License-Identifier: GPL-3.0-or-later */
/* IPv6 addresses, and routers that use them, with a simulated clock. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "network/fabric.h"
#include "network/ipv6.h"
#include "network/packet.h"

enum { A = 0, B, C, HOSTS, MS = 1000000, KEEP = 32, L4 = MCF_ETH + MCF_IP6_HEADER };
static const char *const names[HOSTS] = {"a", "b", "c"};
static const uint8_t macs[HOSTS][6] = {{0x52, 0x54, 0, 0, 0, 1}, {0x52, 0x54, 0, 0, 0, 2}, {0x52, 0x54, 0, 0, 0, 3}};
static const char *const addresses[HOSTS] = {"fd00:1::a", "fd00:1::b", "fd00:2::c"};
typedef struct { uint8_t data[MCF_ETH_MAX]; size_t length; } packet;
static packet got[HOSTS][KEEP];
static int count[HOSTS], internet, answering = 1;
static mcf_topology *t;
static mcf_fabric *f;
static int64_t now = 1000;

#define TOP "[global]\nversion=1\n"
/* Three routers in a triangle, with a and b at the first, c at the second, and d at the third, without IPv6. */
#define NETWORK(routing, link, rule) TOP routing "[routers]\n" \
    "r1|R\n-iface|int1|address=10.0.1.1/24|address6=fd00:1::1/64|dhcp=server\n" \
    "-iface|int2|address=10.0.12.1/30|address6=fd00:12::1/64\n-iface|int3|address=10.0.13.1/30|address6=fd00:13::1/64\n" rule \
    "r2|R\n-iface|int1|address=10.0.2.1/24|address6=fd00:2::1/64\n" \
    "-iface|int2|address=10.0.12.2/30|address6=fd00:12::2/64\n-iface|int3|address=10.0.23.1/30|address6=fd00:23::1/64\n" \
    "r3|R\n-iface|int1|address=10.0.13.2/30|address6=fd00:13::2/64\n-iface|int2|address=10.0.23.2/30|address6=fd00:23::2/64\n" \
    "-iface|int3|address=10.0.3.1/24\n[switches]\ns1|S\n-iface|intX\n[hosts]\na|A\n-iface|i\nb|B\n-iface|i\nc|C\n-iface|i\nd|D\n-iface|i\n" \
    "[links]\nr1.int1|s1.intX\na.i|s1.intX\nb.i|s1.intX\nc.i|r2.int1\nr1.int2|r2.int2|" link "\nr1.int3|r3.int1\nr2.int3|r3.int2\nd.i|r3.int3\n"

static mcf_ip6 ip(const char *text)
{
    mcf_ip6 x = {{0}};
    CHECK(mcf_ip6_read(text, &x));
    return x;
}

static int is(const uint8_t *where, const char *text)
{
    const mcf_ip6 x = mcf_ip6_at(where), y = ip(text);
    return mcf_ip6_same(&x, &y);
}

static int at(const char *name) { return mcf_topology_find(t, name); }

static void send(int host, const uint8_t *p, size_t n) { mcf_fabric_from_host(f, at(names[host]), p, n, now * MS); }

/* Hosts answer when they are asked for their MAC address, as a system would. */
static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context;
    for (int i = 0; i < HOSTS; i++) {
        if (at(names[i]) != iface)
            continue;
        const mcf_ip6 mine = ip(addresses[i]);
        if (n >= L4 + 24 && mcf_get16(frame + 12) == MCF_TYPE_IP6 && frame[L4] == MCF_ND_WANTED && !memcmp(frame + L4 + 8, mine.b, 16)) {
            uint8_t p[MCF_ND_LARGEST];
            const mcf_ip6 to = mcf_ip6_at(frame + MCF_IP6_SOURCE);
            CHECK(mcf_nd_right(frame, n) && frame[0] == 0x33 && frame[2] == 0xFF && frame[5] == mine.b[15]);
            if (answering)
                send(i, p, mcf_nd_answer(p, macs[i], 0, &mine, frame + 6, &to));
            continue;
        }
        if (count[i] < KEEP) {
            memcpy(got[i][count[i]].data, frame, n);
            got[i][count[i]++].length = n;
        }
    }
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context, (void)device, (void)frame, (void)n;
    internet++;
}

static void begin(const char *text)
{
    mcf_fabric_free(f);
    CHECK(mcf_topology_parse(t, text));
    if (t->error[0])
        puts(t->error);
    f = mcf_fabric_new(t, &(mcf_fabric_callbacks){.to_host = to_host, .to_internet = to_internet}, NULL, 0, 7);
    memset(count, 0, sizeof count);
    answering = 1;
}

static void wait_for(int ms)
{
    for (int i = 0; i < ms; i += 250) {
        now += 250;
        mcf_fabric_run(f, now * MS);
        mcf_fabric_tick(f, now * MS);
    }
}

/* Builds a packet with 'size' bytes behind the IPv6 header. */
static size_t build(uint8_t *p, int host, const char *router, const char *to, int protocol, int hops, size_t size)
{
    const mcf_ip6 from = ip(addresses[host]), dest = ip(to);
    memset(p, 0, L4 + size);
    mcf_ip6_wrap(p, t->ifaces[at(router)].mac, macs[host], protocol, &from, &dest, size);
    p[MCF_IP6_HOPS] = (uint8_t)hops;
    if (protocol == MCF_ICMP6) {
        p[L4] = MCF_IP6_PING;
        mcf_put32(p + L4 + 4, 0x12340001);
        mcf_icmp6_sign(p, L4 + size);
    }
    return L4 + size;
}

/* The last packet that a host got with an ICMPv6 message of this type, or an empty one. */
static const uint8_t *heard(int host, int type)
{
    for (int i = count[host]; i--;)
        if (got[host][i].data[L4] == type)
            return got[host][i].data;
    return got[host][KEEP - 1].data;
}

/* Sends it, and returns the last packet that a host then got, or an empty one. */
static const uint8_t *after(int host, int hears, const uint8_t *p, size_t n)
{
    static const uint8_t nothing[L4 + 100];
    memset(count, 0, sizeof count);
    send(host, p, n);
    wait_for(500);
    return count[hears] ? got[hears][count[hears] - 1].data : nothing;
}

static void test_text(void)
{
    static const char *const good[][2] = {
        {"::", "::"}, {"::1", "::1"}, {"1::", "1::"}, {"FD00:1:0:0:0:0:0:1", "fd00:1::1"}, {"1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8"},
        {"2001:db8:0:0:1:0:0:1", "2001:db8::1:0:0:1"}, {"1:0:0:2:0:0:0:3", "1:0:0:2::3"}, {"1:0:2:3:4:5:6:7", "1:0:2:3:4:5:6:7"},
        {"0:0:1::", "0:0:1::"}, {"fe80::0a0b", "fe80::a0b"}, {"1:2:3:4:5:6:0:0", "1:2:3:4:5:6::"}, {"0:0:3:4:5:6:7:8", "::3:4:5:6:7:8"}};
    static const char *const bad[] = {"", ":", ":::", "1", "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8:9", "1::2::3", "12345::", "g::", "1:", ":1",
                                      "1:2:3:4:5:6:7:8::", "1::2:", "10.0.0.1", "::1 ", "1:2:3:4::5:6:7:8"};
    char out[MCF_IP6_TEXT];
    mcf_ip6 x, y;
    int bits;
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) {
        CHECK(mcf_ip6_read(good[i][0], &x));
        mcf_ip6_format(out, &x);
        if (strcmp(out, good[i][1]) != 0)
            printf("%s became %s\n", good[i][0], out);
        CHECK(!strcmp(out, good[i][1]) && mcf_ip6_read(out, &y) && mcf_ip6_same(&x, &y));
    }
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(!mcf_ip6_read(bad[i], &x));
    memset(x.b, 0xFF, 16);
    mcf_ip6_format(out, &x);
    CHECK(strlen(out) == 39);
    CHECK(mcf_ip6_read_prefix("fd00:1::1/64", &x, &bits) && bits == 64 && !mcf_ip6_read_prefix("fd00::1/129", &x, &bits) &&
          !mcf_ip6_read_prefix("fd00::1", &x, &bits) && !mcf_ip6_read_prefix("fd00::1/", &x, &bits) && !mcf_ip6_read_prefix("fd00::1/6x", &x, &bits));
    x = ip("fd00:1:2:3::"), y = ip("fd00:1:2:2::");
    CHECK(mcf_ip6_near(&x, &y, 63) && !mcf_ip6_near(&x, &y, 64) && mcf_ip6_near(&x, &y, 0) && mcf_ip6_near(&x, &x, 128));
    x = mcf_ip6_network(&x, 63);
    CHECK(mcf_ip6_same(&x, &y));
}

static int wrong(const char *text, const char *says)
{
    const int ok = !mcf_topology_parse(t, text) && strstr(t->error, says);
    if (!ok)
        printf("instead of '%s': %s\n", says, t->error);
    return ok;
}

static void test_files(void)
{
#define R(settings) TOP "[routers]\nr|R\n-iface|i|" settings "\n"
#define TWO(a, b, link) TOP "[routers]\nr|R\n-iface|i|address=10.0.0.1/24" a "\nq|Q\n-iface|i|address=10.0.0.2/24" b "\n[links]\nr.i|q.i" link "\n"
    CHECK(mcf_topology_parse(t, R("address=10.0.0.1/24|address6=2001:db8::1/64")) && t->ifaces[0].bits6 == 64);
    CHECK(wrong(R("address=10.0.0.1/24|address6=fd00::1"), "line 5: 'fd00::1' is not a valid IPv6 address"));
    CHECK(wrong(R("address=10.0.0.1/24|address6=fd00::1/127"), "from 16 to 126"));
    CHECK(wrong(R("address=10.0.0.1/24|address6=fd00:1::/64"), "the network itself"));
    CHECK(wrong(R("address=10.0.0.1/24|address6=fe80::1/64"), "begins with fd"));
    CHECK(wrong(R("address=10.0.0.1/24|address6=ff02::1/64"), "begins with fd"));
    CHECK(wrong(R("address6=fd00::1/64"), "address="));
    CHECK(wrong(R("nat|address6=fd00::1/64"), "beside IPv4"));
    CHECK(mcf_topology_parse(t, TWO("|address6=fd00::1/64", "|address6=fd00::2/64", "")));
    CHECK(mcf_topology_parse(t, TWO("|address6=fd00::1/64", "", "")));
    CHECK(wrong(TWO("|address6=fd00::1/64", "|address6=fd00::1/64", ""), "have the same IPv6 address"));
    CHECK(wrong(TWO("|address6=fd00::1/64", "|address6=fd00:0:0:1::2/64", ""), "must have the same prefix"));
    CHECK(wrong(TWO("|address6=fd00::1/64", "", "|mtu=1279"), "at least 1280"));
    CHECK(mcf_topology_parse(t, TWO("|address6=fd00::1/64", "", "|mtu=1280")) && mcf_topology_parse(t, TWO("", "", "|mtu=1000")));
    CHECK(wrong(TOP "mtu=1000\n[routers]\nr|R\n-iface|i|address=10.0.0.1/24|address6=fd00::1/64\n[hosts]\nh|H\n-iface|i\n[links]\nr.i|h.i\n", "at least 1280"));
    CHECK(wrong(TOP "[routers]\nr|R\n-iface|i|address=10.0.0.1/24|address6=fd00::1/64\n-iface|k|address=10.0.1.1/24|address6=fd00::2/48\n", "overlaps"));
#define REGIONS(second, path) TOP "[clouds]\nc|C\n-region|x|address=10.0.0.1/24|address6=fd00:1::1/64\n-region|y|address=10.0.1.1/24" second "\n-path|x|y|" path "\n"
    CHECK(mcf_topology_parse(t, REGIONS("|address6=fd00:2::1/64|nat", "delay=1ms|mtu=1280")));
    CHECK(mcf_topology_parse(t, REGIONS("", "mtu=1000")));
    CHECK(wrong(REGIONS("|address6=fd00:2::1/64", "mtu=1279"), "at least 1280, also from here to 'x'"));
    CHECK(wrong(REGIONS("|address6=fd00:1::2/64", "delay=1ms"), "overlaps"));
}

/* What a computer needs to choose an address by itself. */
static void test_announcements(void)
{
    begin(NETWORK("", "mtu=1300", ""));
    wait_for(250);
    const uint8_t *p = got[A][0].data;
    const uint8_t *mac = t->ifaces[at("r1.int1")].mac;
    const mcf_ip6 local = mcf_ip6_local(mac), source = mcf_ip6_at(p + MCF_IP6_SOURCE);
    CHECK(count[A] == 1 && count[B] == 1 && count[C] == 1 && mcf_nd_right(p, got[A][0].length) && p[L4] == MCF_ND_ROUTER);
    CHECK(is(p + MCF_IP6_DEST, "ff02::1") && mcf_ip6_same(&source, &local) && !memcmp(p, "\x33\x33\0\0\0\1", 6));
    CHECK(mcf_get16(p + L4 + 6) == 1800 && !p[L4 + 5] && !memcmp(mcf_nd_mac(p, got[A][0].length, MCF_ND_MAC), mac, 6));
    CHECK(p[L4 + 24] == 5 && mcf_get32(p + L4 + 28) == 1500);
    CHECK(p[L4 + 32] == 3 && p[L4 + 34] == 64 && p[L4 + 35] == 0xC0 && is(p + L4 + 48, "fd00:1::"));
    CHECK(is(got[C][0].data + L4 + 48, "fd00:2::"));
    wait_for(59000);
    CHECK(count[A] == 1);
    wait_for(1000);
    CHECK(count[A] == 2);
    /* Somebody who has just started asks. Without an address yet, everybody gets the answer. */
    uint8_t q[MCF_ND_LARGEST] = {0};
    mcf_ip6 from = {{0}};
    mcf_ip6_wrap(q, (const uint8_t *)"\x33\x33\0\0\0\2", macs[A], MCF_ICMP6, &from, &mcf_ip6_all_routers, 8);
    q[L4] = MCF_ND_ROUTER_WANTED;
    q[MCF_IP6_HOPS] = 255;
    mcf_icmp6_sign(q, L4 + 8);
    after(A, B, q, L4 + 8);
    p = heard(B, MCF_ND_ROUTER);
    CHECK(count[B] == 2 && is(p + MCF_IP6_DEST, "ff02::1") && count[A] == 1); /* b also gets the question */
    from = mcf_ip6_local(macs[A]);
    memcpy(q + MCF_IP6_SOURCE, from.b, 16);
    mcf_icmp6_sign(q, L4 + 8);
    p = after(A, A, q, L4 + 8);
    CHECK(count[A] == 1 && p[L4] == MCF_ND_ROUTER && !memcmp(p, macs[A], 6) && mcf_nd_right(p, got[A][0].length));
    /* Not if a router has passed it on, or it is damaged. */
    q[MCF_IP6_HOPS] = 254;
    after(A, A, q, L4 + 8);
    CHECK(!count[A]);
    q[MCF_IP6_HOPS] = 255;
    q[L4 + 5] = 1;
    after(A, A, q, L4 + 8);
    CHECK(!count[A]);
    /* A router that is off is silent, and says so soon when it is on again. */
    mcf_fabric_power(f, t->ifaces[at("r1.int1")].device, 0, now * MS);
    memset(count, 0, sizeof count);
    wait_for(70000);
    CHECK(!count[A] && count[C]);
    mcf_fabric_power(f, t->ifaces[at("r1.int1")].device, 1, now * MS);
    wait_for(500);
    CHECK(count[A] == 1);
}

static void test_neighbors(void)
{
    uint8_t p[MCF_ETH_MAX];
    begin(NETWORK("", "mtu=1300", ""));
    wait_for(250);
    const uint8_t *mac = t->ifaces[at("r1.int1")].mac, *q;
    mcf_ip6 wanted = ip("fd00:1::1");
    q = after(A, A, p, mcf_nd_ask(p, macs[A], &wanted));
    CHECK(count[A] == 1 && q[L4] == MCF_ND_FOUND && q[L4 + 4] == 0xE0 && is(q + L4 + 8, "fd00:1::1") && !memcmp(q, macs[A], 6) &&
          mcf_nd_right(q, got[A][0].length) && !memcmp(mcf_nd_mac(q, got[A][0].length, MCF_ND_TARGET_MAC), mac, 6));
    wanted = mcf_ip6_local(mac);
    CHECK(after(A, A, p, mcf_nd_ask(p, macs[A], &wanted))[L4] == MCF_ND_FOUND);
    /* Is this address free? No, and everybody is told. */
    wanted = ip("fd00:1::1");
    size_t n = mcf_nd_ask(p, macs[A], &wanted) - 8;
    memset(p + MCF_IP6_SOURCE, 0, 16);
    mcf_put16(p + MCF_ETH + 4, 24);
    mcf_icmp6_sign(p, n);
    after(A, B, p, n);
    q = heard(B, MCF_ND_FOUND);
    CHECK( q[L4 + 4] == 0xA0 && is(q + MCF_IP6_DEST, "ff02::1"));
    wanted = ip("fd00:12::1"); /* it is this router's, but on another network */
    after(A, A, p, mcf_nd_ask(p, macs[A], &wanted));
    CHECK(!count[A]);
    /* The table that people can look at. The host is in it by its link-local address, from which it asked. */
    static mcf_learned e[MCF_MAX_LEARNED];
    after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64));
    int next = 0;
    const int known = mcf_fabric_learned(f, t->ifaces[at("r1.int1")].device, e);
    for (int i = 0; i < known; i++)
        next += e[i].known && is(e[i].ip.b, "fd00:12::2");
    CHECK(known == 2 && next == 1);
    /* Broken options do not lead anywhere. */
    for (size_t k = L4; k < L4 + 32; k++)
        for (int v = 0; v < 256; v += 5) {
            n = mcf_nd_ask(p, macs[A], &wanted);
            p[k] = (uint8_t)v;
            mcf_icmp6_sign(p, n);
            send(A, p, n);
            send(A, p, k);
        }
}

static int has_route(const mcf_route_entry *e, int rows, const char *network, const char *via)
{
    int found = 0;
    for (int i = 0; i < rows; i++)
        found += e[i].bits6 == 64 && is(e[i].network6.b, network) && (via ? !e[i].direct && is(e[i].via6.b, via) : e[i].direct);
    return found == 1;
}

static void test_ways(void)
{
    static mcf_route_entry e[MCF_ROUTE_ROWS];
    uint8_t p[MCF_ETH_MAX];
    begin(NETWORK("", "mtu=1300", ""));
    wait_for(250);
    const uint8_t *q = after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_PING && q[MCF_IP6_HOPS] == 62 && is(q + MCF_IP6_SOURCE, "fd00:1::a") && mcf_icmp6_right(q, L4 + 64) &&
          !memcmp(q + 6, t->ifaces[at("r2.int1")].mac, 6));
    /* The routers answer too, near and far, also if everybody is asked. */
    CHECK(is(after(A, A, p, build(p, A, "r1.int1", "fd00:1::1", MCF_ICMP6, 64, 64)) + MCF_IP6_SOURCE, "fd00:1::1") && got[A][0].data[L4] == MCF_IP6_PONG);
    q = after(A, A, p, build(p, A, "r1.int1", "fd00:23::2", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_PONG && mcf_icmp6_right(q, L4 + 64) && is(q + MCF_IP6_SOURCE, "fd00:23::2"));
    q = after(A, A, p, build(p, A, "r1.int1", "ff02::1", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_PONG && q[MCF_IP6_SOURCE] == 0xFE);
    /* traceroute sees each router. */
    q = after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 1, 64));
    CHECK(q[L4] == MCF_IP6_EXPIRED && is(q + MCF_IP6_SOURCE, "fd00:1::1") && !memcmp(q + L4 + 8, p + MCF_ETH, 104) && mcf_icmp6_right(q, got[A][0].length));
    q = after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_UDP, 2, 64));
    CHECK(q[L4] == MCF_IP6_EXPIRED && is(q + MCF_IP6_SOURCE, "fd00:12::2"));
    q = after(A, A, p, build(p, A, "r1.int1", "fd00:2::1", MCF_UDP, 64, 64));
    CHECK(q[L4] == MCF_IP6_UNREACHABLE && q[L4 + 1] == 4 && is(q + MCF_IP6_SOURCE, "fd00:2::1"));
    /* Nowhere, also not the internet. */
    q = after(A, A, p, build(p, A, "r1.int1", "2606:4700::1111", MCF_TCP, 64, 64));
    CHECK(q[L4] == MCF_IP6_UNREACHABLE && !q[L4 + 1] && !internet);
    after(A, A, p, build(p, A, "r1.int1", "fd00:2::77", MCF_ICMP6, 64, 64));
    CHECK(!count[A]);
    wait_for(4000);
    CHECK(count[A] == 1 && got[A][0].data[L4] == MCF_IP6_UNREACHABLE && got[A][0].data[L4 + 1] == 3);
    /* Too big for the link between the routers. */
    q = after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 1300));
    CHECK(q[L4] == MCF_IP6_TOO_BIG && mcf_get32(q + L4 + 4) == 1300 && got[A][0].length == MCF_ETH + 1280 && !count[C] &&
          mcf_icmp6_right(q, MCF_ETH + 1280));
    CHECK(after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 1260))[L4] == MCF_IP6_PING);
    /* No errors about errors, or for link-local addresses that lead elsewhere. */
    size_t n = build(p, A, "r1.int1", "fd00:9::1", MCF_ICMP6, 64, 64);
    p[L4] = MCF_IP6_EXPIRED;
    after(A, A, p, n);
    CHECK(!count[A]);
    n = build(p, A, "r1.int1", "fe80::77", MCF_ICMP6, 64, 64);
    after(A, A, p, n);
    CHECK(!count[A]);
    n = build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64);
    const mcf_ip6 local = mcf_ip6_local(macs[A]);
    memcpy(p + MCF_IP6_SOURCE, local.b, 16);
    after(A, C, p, n);
    CHECK(!count[C]);

    /* Five networks have IPv6. That of d has none. The other way is used once a link is cut. */
    const int r1 = t->ifaces[at("r1.int1")].device;
    CHECK(mcf_fabric_routes(f, r1, e) == 6 + 5 && !e[5].bits6 && has_route(e, 11, "fd00:1::", NULL) && has_route(e, 11, "fd00:2::", "fd00:12::2"));
    mcf_fabric_link(f, at("r1.int2"))->down = mcf_fabric_link(f, at("r2.int2"))->down = MCF_CUT;
    mcf_fabric_cut(f, now * MS);
    wait_for(1500);
    q = after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_PING && q[MCF_IP6_HOPS] == 61);
    CHECK(has_route(e, mcf_fabric_routes(f, r1, e), "fd00:2::", "fd00:13::2"));
    mcf_fabric_link(f, at("r1.int2"))->down = mcf_fabric_link(f, at("r2.int2"))->down = 0;
    mcf_fabric_cut(f, now * MS);
    wait_for(1500);
    CHECK(after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64))[MCF_IP6_HOPS] == 62);

    /* Damaged packets of any length do no harm. */
    for (size_t k = 0; k < 118; k++)
        for (int protocol = 0; protocol < 61; protocol++) {
            n = build(p, A, "r1.int1", "fd00:2::c", protocol, 64, 64);
            p[k] ^= 0xFF;
            send(A, p, n);
            send(A, p, k);
            wait_for(250);
        }
}

static void test_limits(void)
{
    uint8_t p[MCF_ETH_MAX];
    /* With manual routing, a router knows only its own networks. */
    begin(NETWORK("routing=manual\n", "mtu=1300", ""));
    wait_for(250);
    CHECK(after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_UNREACHABLE);
    CHECK(after(A, A, p, build(p, A, "r1.int1", "fd00:12::1", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_PONG);
}

/* Three routers in a row, with a test host at each end, and VM a beside the first. */
#define ROW(routing, r1, r2, r3) TOP routing "[routers]\n" \
    "r1|R\n-iface|int1|address=10.0.1.1/24|address6=fd00:1::1/64\n-iface|int2|address=10.0.12.1/30|address6=fd00:12::1/64\n" r1 \
    "r2|R\n-iface|int1|address=10.0.12.2/30|address6=fd00:12::2/64\n-iface|int2|address=10.0.23.1/30|address6=fd00:23::1/64\n" r2 \
    "r3|R\n-iface|int1|address=10.0.23.2/30|address6=fd00:23::2/64\n-iface|int2|address=10.0.3.1/24|address6=fd00:3::1/64\n" r3 \
    "[switches]\ns1|S\n-iface|intX\n[hosts]\na|A\n-iface|i\nb|B\n-iface|i\nc|C\n-iface|i\n[test-hosts]\n" \
    "x|X\n-iface|i|address=10.0.1.10/24|address6=fd00:1::10/64\ny|Y\n-iface|i|address=10.0.3.10/24|address6=fd00:3::10/64\nz|Z\n-iface|i|address=10.0.1.11/24\n" \
    "[links]\nr1.int1|s1.intX\na.i|s1.intX\nx.i|s1.intX\nz.i|s1.intX\nr1.int2|r2.int1\nr2.int2|r3.int1\nr3.int2|y.i\n"

static mcf_probe probe(const char *from, const char *to, int ttl, int port)
{
    const mcf_ip6 dest = ip(to);
    mcf_fabric_probe6(f, t->ifaces[at(from)].device, &dest, ttl, port, now * MS);
    for (int i = 0; i < 20 && mcf_fabric_probe_result(f).state == MCF_PROBE_WAITING; i++)
        wait_for(250);
    return mcf_fabric_probe_result(f);
}

static int answers(const char *from, const char *to)
{
    const mcf_probe r = probe(from, to, 64, 0);
    return r.state == MCF_PROBE_REPLY && r.six && is(r.from6.b, to);
}

/* Pings, traceroute and TCP pings that test hosts and routers send. */
static void test_probes(void)
{
    static mcf_route_entry e[MCF_ROUTE_ROWS];
    mcf_ip6 found;
    mcf_probe r;
    uint8_t p[MCF_ETH_MAX];
    begin(ROW("", "", "", ""));
    CHECK(answers("x.i", "fd00:1::1") && answers("x.i", "fd00:3::10") && answers("y.i", "fd00:1::10") && answers("r2.int1", "fd00:3::10"));
    CHECK(answers("x.i", "fd00:1::10") && answers("x.i", "fd00:1::a") == 0); /* itself; and a, which has not learned to answer pings */
    const char *const hops[] = {"fd00:1::1", "fd00:12::2", "fd00:23::2", "fd00:3::10"};
    for (int i = 0; i < 4; i++) {
        r = probe("x.i", "fd00:3::10", i + 1, 0);
        CHECK(r.state == (i < 3 ? MCF_PROBE_EXPIRED : MCF_PROBE_REPLY) && is(r.from6.b, hops[i]));
    }
    r = probe("x.i", "fd00:9::1", 64, 0);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && is(r.from6.b, "fd00:1::1"));
    r = probe("x.i", "fd00:3::99", 64, 0);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && is(r.from6.b, "fd00:23::2"));
    r = probe("r3.int1", "fd00:3::99", 64, 0); /* it finds out by itself */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && is(r.from6.b, "fd00:3::1"));
    CHECK(probe("z.i", "fd00:1::1", 64, 0).state == MCF_PROBE_UNREACHABLE); /* it has no IPv6 address */
    CHECK(probe("x.i", "fd00:3::10", 64, 80).state == MCF_PROBE_REFUSED && probe("x.i", "fd00:23::2", 64, 80).state == MCF_PROBE_REFUSED);
    CHECK(mcf_fabric_routes(f, t->ifaces[at("x.i")].device, e) == 4 && e[2].six && e[2].direct && e[3].six && !e[3].bits6 && is(e[3].via6.b, "fd00:1::1"));

    /* An open port of a VM: the SYN is a real one, and it is told that this was all. */
    const mcf_ip6 a = ip("fd00:1::a"), x = ip("fd00:1::10");
    for (int flags = 0x12; flags; flags = flags == 0x12 ? 0x14 : 0) { /* SYN and ACK, then RST and ACK */
        memset(count, 0, sizeof count);
        mcf_fabric_probe6(f, t->ifaces[at("x.i")].device, &a, 64, 22, now * MS);
        const uint8_t *syn = got[A][count[A] - 1].data;
        const size_t n = got[A][count[A] - 1].length;
        CHECK(count[A] && syn[20] == MCF_TCP && syn[L4 + 13] == 2 && syn[L4 + 3] == 22 && n == L4 + 24 &&
              !mcf_checksum(mcf_sum(MCF_TCP + 24, syn + MCF_IP6_SOURCE, 32 + 24)));
        memset(p, 0, sizeof p);
        memcpy(p + L4, syn + L4 + 2, 2);
        memcpy(p + L4 + 2, syn + L4, 2);
        mcf_put32(p + L4 + 8, mcf_get32(syn + L4 + 4) + 1);
        p[L4 + 12] = 0x50;
        p[L4 + 13] = (uint8_t)flags;
        mcf_ip6_wrap(p, syn + 6, macs[A], MCF_TCP, &a, &x, 20);
        mcf_put16(p + L4 + 16, mcf_checksum(mcf_sum(MCF_TCP + 20, p + MCF_IP6_SOURCE, 32 + 20)) ^ 1);
        send(A, p, L4 + 20); /* damaged */
        CHECK(mcf_fabric_probe_result(f).state == MCF_PROBE_WAITING);
        mcf_put16(p + L4 + 16, 0);
        mcf_put16(p + L4 + 16, mcf_checksum(mcf_sum(MCF_TCP + 20, p + MCF_IP6_SOURCE, 32 + 20)));
        memset(count, 0, sizeof count);
        send(A, p, L4 + 20);
        r = mcf_fabric_probe_result(f);
        CHECK(r.state == (flags == 0x12 ? MCF_PROBE_REPLY : MCF_PROBE_REFUSED) && is(r.from6.b, "fd00:1::a"));
        CHECK(count[A] == (flags == 0x12) && (!count[A] || got[A][0].data[L4 + 13] == 4));
    }

    /* A test host is no router, and says so. The address of a VM is known once it has answered for it. */
    const uint8_t *q = after(A, A, p, mcf_nd_ask(p, macs[A], &x));
    CHECK(q[L4] == MCF_ND_FOUND && q[L4 + 4] == 0x60);
    CHECK(mcf_fabric_address6(f, "a", &found) && is(found.b, "fd00:1::a") && !mcf_fabric_address6(f, "b", &found) &&
          mcf_fabric_address6(f, "x", &found) && is(found.b, "fd00:1::10") && mcf_fabric_address6(f, "r3.int2", &found) && is(found.b, "fd00:3::1") &&
          mcf_fabric_address6(f, "r2", &found) && is(found.b, "fd00:12::2") && !mcf_fabric_address6(f, "z", &found) &&
          mcf_fabric_address6(f, "fd00::7", &found) && !mcf_fabric_address6(f, "ff02::1", &found) && !mcf_fabric_address6(f, "nobody", &found));
    mcf_fabric_unplugged(f, at("a"));
    CHECK(!mcf_fabric_address6(f, "a", &found));

    CHECK(wrong(ROW("", "", "", "") "[test-hosts]\nw|W\n-iface|i|address=10.0.7.1/24|address6=fd00:7::1/64|gateway6=fd00:8::1\n", "the same prefix"));
    CHECK(wrong(ROW("", "", "", "") "[test-hosts]\nw|W\n-iface|i|address=10.0.7.1/24|gateway6=fd00:8::1\n", "the same prefix"));
}

/* a, b and test host x are in one region, and c in another. The third region has no IPv6. */
#define CLOUD(routing) TOP routing "[clouds]\ncl|Cloud\n-region|one|address=10.0.1.1/24|address6=fd00:1::1/64\n-region|two|address=10.0.2.1/24|address6=fd00:2::1/64|nat\n" \
    "-region|three|address=10.0.3.1/24\n-path|one|two|delay=50ms|mtu=1400\n-oneway|two|one|delay=30ms|mtu=1300\n[hosts]\na|A\n-iface|i\nb|B\n-iface|i\nc|C\n-iface|i\n" \
    "[test-hosts]\nx|X\n-iface|i|address=10.0.1.10/24|address6=fd00:1::10/64\ny|Y\n-iface|i|address=10.0.2.10/24|address6=fd00:2::10/64\n" \
    "z|Z\n-iface|i|address=10.0.3.10/24\n[links]\na.i|one.intX\nb.i|one.intX\nx.i|one.intX\nc.i|two.intX\ny.i|two.intX\nz.i|three.intX\n" \
    "[egress]\none|two|10\none|one|1\ntwo|one|100\ntwo|internet|5\nx|y|3\nx|10.0.0.0/8|7\nx|fd00:1::/64|2\nx|default|4\n"

static void try_address(int host, const char *address);

static const mcf_region_cost *region_cost(const char *from, const char *to)
{
    return mcf_book_region(mcf_fabric_egress(f), t->ifaces[mcf_topology_region(t, from)].region, t->ifaces[mcf_topology_region(t, to)].region);
}

static uint64_t cost_to(const char *to)
{
    mcf_egress_status e;
    for (int i = 0; mcf_book_rule(mcf_fabric_egress(f), i, &e); i++)
        if (!strcmp(e.set.to, to))
            return e.bytes;
    CHECK(!"there is no such rule");
    return 0;
}

/* Regions of a cloud, and what their IPv6 traffic costs. */
static void test_cloud(void)
{
    uint8_t p[MCF_ETH_MAX];
    mcf_ip6 found;
    for (int manual = 0; manual < 2; manual++) { /* it has no routes, so this makes no difference */
        begin(manual ? CLOUD("routing=manual\n") : CLOUD(""));
        wait_for(250);
        CHECK(count[A] == 1 && got[A][0].data[L4] == MCF_ND_ROUTER && is(got[A][0].data + L4 + 48, "fd00:1::") && is(got[C][0].data + L4 + 48, "fd00:2::"));
        const uint8_t *q = after(A, C, p, build(p, A, "cl.r1", "fd00:2::c", MCF_ICMP6, 64, 64));
        CHECK(q[L4] == MCF_IP6_PING && q[MCF_IP6_HOPS] == 63 && is(q + MCF_IP6_SOURCE, "fd00:1::a") && !memcmp(q + 6, t->ifaces[at("cl.r2")].mac, 6));
        CHECK(region_cost("one", "two")->bytes == 104 && region_cost("one", "two")->cost == 104 * 10 / 1e9 && !region_cost("two", "one")->bytes);
        /* Both gateways answer, the far one after the whole way. */
        CHECK(answers("x.i", "fd00:1::1") && answers("x.i", "fd00:2::1") && answers("x.i", "fd00:2::10"));
        const mcf_ip6 far = ip("fd00:2::1");
        mcf_fabric_probe6(f, t->ifaces[at("x.i")].device, &far, 64, 0, now * MS);
        for (int i = 0; i < 200 && mcf_fabric_probe_result(f).state == MCF_PROBE_WAITING; i++)
            mcf_fabric_run(f, ++now * MS);
        CHECK(mcf_fabric_probe_result(f).state == MCF_PROBE_REPLY && mcf_fabric_probe_result(f).time_ns >= 80 * MS && mcf_fabric_probe_result(f).time_ns < 81 * MS);
        CHECK(probe("x.i", "fd00:2::10", 1, 0).state == MCF_PROBE_EXPIRED && is(mcf_fabric_probe_result(f).from6.b, "fd00:1::1"));
        CHECK(probe("x.i", "fd00:2::10", 64, 80).state == MCF_PROBE_REFUSED && probe("x.i", "fd00:2::1", 64, 80).state == MCF_PROBE_REFUSED);
        /* The far region finds out that nobody is there, and tells the sender. */
        mcf_probe r = probe("x.i", "fd00:2::99", 64, 0);
        CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && is(r.from6.b, "fd00:2::1"));
        r = probe("x.i", "2606:4700::1111", 64, 0); /* also where IPv4 reaches the internet */
        CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && is(r.from6.b, "fd00:1::1") && !internet);
        CHECK(probe("y.i", "2606:4700::1111", 64, 0).state == MCF_PROBE_UNREACHABLE && !internet);
        /* Each way has its own MTU. */
        q = after(A, A, p, build(p, A, "cl.r1", "fd00:2::c", MCF_ICMP6, 64, 1361));
        CHECK(q[L4] == MCF_IP6_TOO_BIG && mcf_get32(q + L4 + 4) == 1400 && is(q + MCF_IP6_SOURCE, "fd00:1::1") && !count[C]);
        q = after(A, A, p, build(p, A, "cl.r1", "fd00:2::1", MCF_ICMP6, 64, 1361));
        CHECK(q[L4] == MCF_IP6_TOO_BIG && mcf_get32(q + L4 + 4) == 1400);
        CHECK(after(A, C, p, build(p, A, "cl.r1", "fd00:2::c", MCF_ICMP6, 64, 1360))[L4] == MCF_IP6_PING);
        q = after(C, C, p, build(p, C, "cl.r2", "fd00:1::a", MCF_ICMP6, 64, 1261));
        CHECK(q[L4] == MCF_IP6_TOO_BIG && mcf_get32(q + L4 + 4) == 1300 && is(q + MCF_IP6_SOURCE, "fd00:2::1"));
    }
    /* The name of a region is the address of its gateway. */
    CHECK(mcf_fabric_address6(f, "two", &found) && is(found.b, "fd00:2::1") && !mcf_fabric_address6(f, "three", &found));
    CHECK(mcf_fabric_address(f, "two") == 0x0A000201 && mcf_fabric_address(f, "three") == 0x0A000301);
    begin(REGIONS("|address6=fd00:2::1/64", "delay=1ms")); /* also if nothing is linked to it */
    CHECK(mcf_fabric_address(f, "y") == 0x0A000101 && mcf_fabric_address6(f, "y", &found) && is(found.b, "fd00:2::1"));
    begin(CLOUD(""));
    wait_for(250);

    /* The first price that fits counts, by all addresses of a device, and subnets only for their own kind. */
    mcf_book_clear(mcf_fabric_egress(f));
    CHECK(answers("x.i", "fd00:2::10") && cost_to("y") == 104 && region_cost("one", "two")->bytes == 104 && region_cost("two", "one")->bytes == 104);
    CHECK(answers("x.i", "fd00:2::1") && cost_to("default") == 104);
    CHECK(answers("x.i", "fd00:1::1") && cost_to("fd00:1::/64") == 104 && !cost_to("10.0.0.0/8"));
    CHECK(region_cost("one", "two")->bytes == 208 && !region_cost("one", "one")->bytes); /* a gateway costs nothing, nor does finding neighbors */
    mcf_fabric_probe(f, t->ifaces[at("x.i")].device, 0x0A000301, 64, 0, now * MS);
    wait_for(500);
    CHECK(mcf_fabric_probe_result(f).state == MCF_PROBE_REPLY && cost_to("10.0.0.0/8") == 84 && cost_to("default") == 104);
    answers("x.i", "fd00:1::a"); /* in the same region: only the ping counts, not the questions for its address */
    CHECK(region_cost("one", "one")->bytes == 104 && cost_to("fd00:1::/64") == 208);

    /* A price for a VM is also for the addresses that it makes up later. */
    char text[3][20] = {"x", "c", "9"}, *field[] = {text[0], text[1], text[2]};
    mcf_egress e;
    CHECK(!mcf_egress_read(t, &e, field, 3) && !mcf_book_set(mcf_fabric_egress(f), &e));
    const uint64_t others = cost_to("default");
    try_address(C, "fd00:2::c");
    probe("x.i", "fd00:2::c", 64, 0);
    CHECK(cost_to("c") == 104 && cost_to("default") == others);
    strcpy(text[1], "::/0");
    CHECK(!mcf_egress_read(t, &e, field, 3) && !mcf_book_set(mcf_fabric_egress(f), &e));
    probe("x.i", "fd00:2::99", 64, 0);
    CHECK(cost_to("::/0") == 104 && cost_to("default") == others);

    /* A region that is off. */
    int two = 0;
    while (strcmp(t->devices[two].name, "two") != 0)
        two++;
    mcf_fabric_power(f, two, 0, now * MS);
    CHECK(!answers("x.i", "fd00:2::10") && answers("x.i", "fd00:1::1"));
    mcf_fabric_power(f, two, 1, now * MS);
    wait_for(500);
    CHECK(answers("x.i", "fd00:2::10"));
}

/* A TCP packet, or another with ports, from any address of a host. */
static size_t build_ports(uint8_t *p, int host, const char *source, const char *router, const char *to, int protocol, unsigned from_port, unsigned to_port)
{
    const mcf_ip6 from = ip(source);
    const size_t n = build(p, host, router, to, protocol, 64, 24);
    memcpy(p + MCF_IP6_SOURCE, from.b, 16);
    mcf_put16(p + L4, from_port);
    mcf_put16(p + L4 + 2, to_port);
    p[L4 + 12] = 0x50;
    p[L4 + 13] = 2;
    return n;
}

/* Puts an extension header of 8 bytes in front of the rest. */
static size_t extend(uint8_t *p, size_t n, int kind, unsigned second, uint32_t rest)
{
    memmove(p + L4 + 8, p + L4, n - L4);
    memset(p + L4, 0, 8);
    p[L4] = p[MCF_ETH + 6];
    p[MCF_ETH + 6] = (uint8_t)kind;
    mcf_put16(p + L4 + 2, second);
    mcf_put32(p + L4 + 4, rest);
    mcf_put16(p + MCF_ETH + 4, (uint32_t)(n - L4 + 8));
    return n + 8;
}

/* A host asks whether somebody has an address already, as each does before it uses one. */
static void try_address(int host, const char *address)
{
    uint8_t p[MCF_ND_LARGEST];
    const mcf_ip6 wanted = ip(address);
    const size_t n = mcf_nd_ask(p, macs[host], &wanted) - 8;
    memset(p + MCF_IP6_SOURCE, 0, 16);
    mcf_put16(p + MCF_ETH + 4, 24);
    mcf_icmp6_sign(p, n);
    send(host, p, n);
}

static int web(const char *from, const char *to, unsigned port)
{
    uint8_t p[MCF_ETH_MAX];
    const uint8_t *q = after(A, C, p, build_ports(p, A, from, "r1.int1", to, MCF_TCP, 4000, port));
    return count[C] && q[MCF_ETH + 6] == MCF_TCP && mcf_get16(q + L4 + 2) == port;
}

static uint64_t packets_of(int at_rule)
{
    mcf_rule_status s = {0};
    CHECK(mcf_firewall_rule(mcf_fabric_firewall(f), t->ifaces[at("r1.int1")].device, at_rule, &s));
    return s.packets;
}

static void test_firewall(void)
{
    uint8_t p[MCF_ETH_MAX];
    const uint8_t *q;
    size_t n;
    begin(NETWORK("", "mtu=1300", "-rule|allow|a|c|tcp/80\n-rule|allow|fd00:1::/64|r1|icmp\n-rule|allow|10.0.0.0/8|any|any\n"
                  "-rule|reject|any|internet|any\n-rule|allow|fd00:1::a|fd00:2::/64|udp/53\n-otherwise|block\n"));
    wait_for(250);
    CHECK(count[A] == 1 && count[C] == 1); /* routers still tell the prefix, */
    const mcf_ip6 r1 = ip("fd00:1::1");
    CHECK(after(A, A, p, mcf_nd_ask(p, macs[A], &r1))[L4] == MCF_ND_FOUND); /* and neighbors find each other */

    /* A rule with names is for the IPv6 addresses of these too, once they are known. */
    CHECK(!web("fd00:1::a", "fd00:2::c", 80));
    try_address(C, "fd00:2::c");
    CHECK(web("fd00:1::a", "fd00:2::c", 80) && !web("fd00:1::a", "fd00:2::c", 81) && packets_of(1) == 1);
    /* The answer comes back, and nothing else. */
    q = after(C, A, p, build_ports(p, C, "fd00:2::c", "r2.int1", "fd00:1::a", MCF_TCP, 80, 4000));
    CHECK(count[A] == 1 && q[MCF_ETH + 6] == MCF_TCP && packets_of(1) == 2);
    after(C, A, p, build_ports(p, C, "fd00:2::c", "r2.int1", "fd00:1::a", MCF_TCP, 80, 4001));
    CHECK(!count[A]);
    /* Computers have several addresses, and change them. Those of others are not theirs. */
    CHECK(web("fd00:1::aaaa", "fd00:2::c", 80) && !web("fd00:9::5", "fd00:2::c", 80));
    try_address(A, "fd00:1::1");
    CHECK(!web("fd00:1::1", "fd00:2::c", 80));
    try_address(B, "fd00:1::b");
    try_address(A, "fd00:1::b");
    CHECK(!web("fd00:1::b", "fd00:2::c", 80));
    char many[20];
    for (int i = 0; i < 20; i++) {
        snprintf(many, sizeof many, "fd00:1::%x", 0x100 + i);
        CHECK(web(many, "fd00:2::c", 80));
    }
    CHECK(web("fd00:1::a", "fd00:2::c", 80));

    /* Pings to the router, also with link-local addresses, and one that it sends itself. */
    CHECK(after(A, A, p, build(p, A, "r1.int1", "fd00:1::1", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_PONG && packets_of(2) == 1);
    after(A, A, p, build(p, A, "r1.int1", "fd00:12::2", MCF_ICMP6, 64, 64)); /* another router */
    CHECK(!count[A]);
    CHECK(answers("r1.int1", "fd00:12::2") && !answers("r2.int1", "fd00:12::1") && probe("r1.int1", "fd00:12::2", 64, 80).state == MCF_PROBE_REFUSED);

    /* Rejecting tells the sender, here for what is not in the lab. */
    q = after(A, A, p, build(p, A, "r1.int1", "2606:4700::1111", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_UNREACHABLE && q[L4 + 1] == 1 && is(q + MCF_IP6_SOURCE, "fd00:1::1"));

    /* An error about something that was let through passes, and no other. */
    n = build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_TCP, 4000, 80);
    p[MCF_IP6_HOPS] = 2;
    q = after(A, A, p, n);
    CHECK(q[L4] == MCF_IP6_EXPIRED && is(q + MCF_IP6_SOURCE, "fd00:12::2"));
    for (int port = 80; port < 82; port++) {
        uint8_t quoted[MCF_IP6_HEADER + 24];
        build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_TCP, 4000, (unsigned)port);
        memcpy(quoted, p + MCF_ETH, sizeof quoted);
        n = build(p, C, "r2.int1", "fd00:1::a", MCF_ICMP6, 64, 8 + sizeof quoted);
        p[L4] = MCF_IP6_TOO_BIG;
        memcpy(p + L4 + 8, quoted, sizeof quoted);
        mcf_icmp6_sign(p, n);
        after(C, A, p, n);
        CHECK(count[A] == (port == 80));
    }

    /* Behind other headers, and in pieces: the later ones go the way of the first. */
    after(A, C, p, extend(p, build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_TCP, 5000, 80), 60, 0, 0));
    CHECK(count[C] == 1);
    after(A, C, p, extend(p, build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_TCP, 5000, 81), 0, 0, 0));
    CHECK(!count[C]);
    for (unsigned port = 53; port < 55; port++) {
        n = extend(p, build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_UDP, 5000, port), 44, 1, port);
        after(A, C, p, n);
        CHECK(count[C] == (port == 53));
    }
    for (unsigned id = 53; id < 56; id++) { /* where the ports would be is only data */
        n = extend(p, build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_UDP, 5000, 53), 44, 24, id);
        after(A, C, p, n);
        CHECK(count[C] == (id == 53));
    }

    /* What hides its ports, or looks like IPv4, passes only where everything does. */
    mcf_firewall *w = mcf_fabric_firewall(f);
    const int router = t->ifaces[at("r1.int1")].device;
    for (int open = 0; open < 2; open++) {
        mcf_firewall_otherwise(w, router, MCF_ALLOW);
        for (int i = open ? 1 : 6; i < 6; i++)
            CHECK(!mcf_firewall_remove(w, router, 1));
        n = extend(p, build_ports(p, A, "fd00:1::a", "r1.int1", "fd00:2::c", MCF_TCP, 5000, 22), 44, 1, 99);
        mcf_put16(p + MCF_ETH + 4, 12);
        after(A, C, p, L4 + 12);
        CHECK(count[C] == open);
        after(A, C, p, build_ports(p, A, "::ffff:a00:105", "r1.int1", "fd00:2::c", MCF_TCP, 5000, 22));
        CHECK(count[C] == open);
        CHECK(web("fd00:1::a", "fd00:2::c", 22));
    }

    /* All of IPv6, and mistakes. */
    begin(NETWORK("", "mtu=1300", "-rule|block|::/0|any|tcp\n-rule|block|0.0.0.0/0|any|icmp\n"));
    CHECK(!web("fd00:1::a", "fd00:2::c", 80) && after(A, C, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_PING);
    CHECK(wrong(NETWORK("", "mtu=1300", "-rule|block|10.0.0.0/8|fd00::1|any\n"), "IPv4 to IPv6") &&
          wrong(NETWORK("", "mtu=1300", "-rule|block|fd00::/8|10.0.0.1|any\n"), "IPv4 to IPv6") &&
          wrong(NETWORK("", "mtu=1300", "-rule|block|fd00::/129|any|any\n"), "no") && wrong(NETWORK("", "mtu=1300", "-rule|block|any|fd00:::1|any\n"), "no"));

    /* Damaged packets of any length do no harm. */
    begin(NETWORK("", "mtu=1300", "-rule|allow|a|c|tcp/80\n-rule|reject|any|any|udp\n"));
    for (size_t k = MCF_ETH; k < 118; k++)
        for (int protocol = 0; protocol < 61; protocol++) {
            n = build(p, A, "r1.int1", "fd00:2::c", protocol, 64, 64);
            p[k] ^= 0xFF;
            send(A, p, n);
            mcf_put16(p + MCF_ETH + 4, (uint32_t)(k > L4 ? k - L4 : 0));
            send(A, p, k > L4 ? k : L4);
        }
}

static const char *set(const char *router, const char *to, const char *via)
{
    char a[60], b[60], *field[2] = {a, b};
    mcf_manual_route r;
    snprintf(a, sizeof a, "%s", to);
    snprintf(b, sizeof b, "%s", via);
    const char *why = mcf_route_read(t, &r, t->ifaces[at(router)].device, field, 2);
    return why ? why : mcf_fabric_add_route(f, &r);
}

static void test_manual(void)
{
    static mcf_route_entry e[MCF_ROUTE_ROWS];
    static mcf_manual_routes all;
    begin(ROW("routing=manual\n", "-route|default|fd00:12::2\n-route|default|10.0.12.2\n", "-route|fd00:3::/64|fd00:23::2\n", ""));
    CHECK(probe("x.i", "fd00:3::10", 64, 0).state != MCF_PROBE_REPLY); /* there is no way back */
    CHECK(!set("r3.int1", "::/0", "fd00:23::1") && !answers("x.i", "fd00:3::10"));
    CHECK(!set("r2.int1", "fd00:1::/64", "fd00:12::1") && answers("x.i", "fd00:3::10") && answers("y.i", "fd00:1::1"));
    /* The table has them behind the router's own networks, and IPv4 has its own default route. */
    const int r1 = t->ifaces[at("r1.int1")].device;
    CHECK(mcf_fabric_routes(f, r1, e) == 6 && e[2].manual && !e[2].six && !e[2].mask && e[5].six && e[5].manual && !e[5].bits6 && is(e[5].via6.b, "fd00:12::2"));
    /* The smallest network counts, and one address is the smallest. */
    CHECK(!set("r2.int1", "fd00:3::10", "fd00:12::1") && !answers("x.i", "fd00:3::10") && answers("x.i", "fd00:3::1"));
    mcf_manual_route r = {.device = t->ifaces[at("r2.int1")].device};
    CHECK(mcf_route_read_network("fd00:3::10", &r) && !mcf_fabric_remove_route(f, &r) && answers("x.i", "fd00:3::10") && mcf_fabric_remove_route(f, &r));
    r.device = r1;
    CHECK(mcf_route_read_network("default", &r) && !mcf_fabric_remove_route(f, &r) && answers("x.i", "fd00:3::10")); /* only the one of IPv4 */
    CHECK(mcf_route_read_network("::/0", &r) && !mcf_fabric_remove_route(f, &r) && !answers("x.i", "fd00:3::10"));
    CHECK(strstr(set("r1.int1", "fd00:3::/64", "10.0.12.2"), "IPv6 address too") && strstr(set("r1.int1", "fd00:3::/64", "fd00:23::1"), "own IPv6 networks") &&
          strstr(set("r1.int1", "fd00:3::/64", "fd00:12::1"), "router itself") && strstr(set("r1.int1", "fd00:3::/64", "fd00:12::"), "network itself") &&
          strstr(set("r1.int1", "fd00:1::/64", "fd00:12::2"), "on that network itself") && strstr(set("r1.int1", "fd00:3::/129", "fd00:12::2"), "a route leads") &&
          strstr(set("r1.int1", "fe80::/64", "fd00:12::2"), "a route leads") && set("r1.int1", "10.0.3.0/24", "fd00:12::2"));
    /* A circle ends, and traceroute shows it. */
    CHECK(!set("r1.int1", "fd00:9::/64", "fd00:12::2") && !set("r2.int1", "fd00:9::/64", "fd00:12::1") &&
          probe("x.i", "fd00:9::1", 64, 0).state == MCF_PROBE_EXPIRED && is(probe("x.i", "fd00:9::1", 5, 0).from6.b, "fd00:1::1"));
    /* What the editor fills in works, and can be written and read again. */
    CHECK(mcf_routing_fill(t, &all) && all.count == 12);
    int six = 0;
    for (int i = 0; i < all.count; i++) {
        char to[MCF_IP6_TEXT + 4], via[MCF_IP6_TEXT], *field[2] = {to, via};
        mcf_route_format(to, via, &all.list[i]);
        six += all.list[i].six;
        CHECK(!mcf_route_read(t, &r, all.list[i].device, field, 2) && mcf_route_same(&r, &all.list[i]) && !mcf_fabric_add_route(f, &r));
    }
    CHECK(six == 6 && answers("x.i", "fd00:3::10") && answers("y.i", "fd00:1::10"));
    CHECK(wrong(ROW("", "-route|default|fd00:12::2\n-route|::/0|fd00:12::2\n", "", ""), "already has a route"));
}

int main(void)
{
    t = malloc(sizeof *t);
    if (!t)
        return 1;
    test_text();
    test_files();
    test_announcements();
    test_neighbors();
    test_ways();
    test_limits();
    test_probes();
    test_manual();
    test_firewall();
    test_cloud();
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
