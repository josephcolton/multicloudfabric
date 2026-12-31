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
                send(i, p, mcf_nd_answer(p, macs[i], &mine, frame + 6, &to));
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
    CHECK(wrong(TOP "[clouds]\nc|C\n-region|x|address=10.0.0.1/24|address6=fd00::1/64\n", "not a valid interface setting"));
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
    /* A firewall that cannot judge IPv6 lets none of it through. */
    begin(NETWORK("", "mtu=1300", "-rule|block|any|any|tcp/80\n"));
    wait_for(250);
    const uint8_t *q = after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64));
    CHECK(q[L4] == MCF_IP6_UNREACHABLE && q[L4 + 1] == 1 && !count[C]);
    /* With manual routing, a router knows only its own networks. */
    begin(NETWORK("routing=manual\n", "mtu=1300", ""));
    wait_for(250);
    CHECK(after(A, A, p, build(p, A, "r1.int1", "fd00:2::c", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_UNREACHABLE);
    CHECK(after(A, A, p, build(p, A, "r1.int1", "fd00:12::1", MCF_ICMP6, 64, 64))[L4] == MCF_IP6_PONG);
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
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
