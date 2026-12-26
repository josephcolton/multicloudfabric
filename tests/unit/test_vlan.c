/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sends frames through switches with VLANs, and routers that have several on one cable. */
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"

enum { MS = 1000000, TOP = 64 };
static mcf_topology *t;
static mcf_fabric *f;
static int64_t now = 1000;
static int got[MCF_MAX_IFACES], tagged[MCF_MAX_IFACES], plain[MCF_MAX_IFACES], tag;
static uint8_t last[MCF_ETH_MAX + MCF_TAG];
static size_t length;
static const uint8_t everyone[6] = {255, 255, 255, 255, 255, 255};

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context;
    got[iface]++;
    length = n;
    memcpy(last, frame, n);
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n) { (void)context, (void)device, (void)frame, (void)n; }

static void captured(void *context, int iface, const uint8_t *frame, size_t n, int64_t at)
{
    (void)context, (void)at;
    if (mcf_tag_size(frame, n)) {
        tagged[iface]++;
        tag = mcf_get16(frame + 14);
    } else {
        plain[iface]++;
    }
}

static void clear(void)
{
    memset(got, 0, sizeof got);
    memset(tagged, 0, sizeof tagged);
    memset(plain, 0, sizeof plain);
    tag = 0;
}

static void start(const char *text)
{
    mcf_fabric_free(f);
    f = NULL;
    const int ok = mcf_topology_parse(t, text);
    CHECK(ok);
    if (!ok) {
        printf("%s\n", t->error);
        exit(1);
    }
    f = mcf_fabric_new(t, &(mcf_fabric_callbacks){to_host, to_internet, captured}, NULL, 0, 7);
    for (int i = 0; i < t->iface_count; i++)
        mcf_fabric_capture(f, i, 1);
    clear();
}

static void bad(const char *text, const char *message)
{
    const int ok = mcf_topology_parse(t, text);
    CHECK(!ok && strstr(t->error, message));
    if (ok || !strstr(t->error, message))
        printf("wanted '%s', got '%s'\n", message, ok ? "no mistake" : t->error);
}

static int at(const char *name)
{
    const int i = mcf_topology_find(t, name);
    CHECK(i >= 0);
    return i < 0 ? 0 : i;
}

static int device(const char *name)
{
    int d = 0;
    while (d < t->device_count && strcmp(t->devices[d].name, name) != 0)
        d++;
    CHECK(d < t->device_count);
    return d;
}

static mcf_probe ping(const char *from, uint32_t to, int ttl)
{
    mcf_fabric_probe(f, device(from), to, ttl, 0, now * MS);
    for (int i = 0; i < 6; i++) {
        mcf_fabric_run(f, now * MS);
        now += 1000;
        mcf_fabric_tick(f, now * MS);
    }
    return mcf_fabric_probe_result(f);
}

static int reaches(const char *from, uint32_t to) { return ping(from, to, 64).state == MCF_PROBE_REPLY; }

/* A frame from a VM, with this VLAN in a tag or -1 for none. */
static void send(const char *host, const uint8_t *to, int vlan, size_t size)
{
    static uint8_t p[MCF_ETH_MAX + MCF_TAG + 100];
    const int i = at(host);
    size_t n = 12;
    memset(p, 0x5A, sizeof p);
    memcpy(p, to, 6);
    memcpy(p + 6, (uint8_t[]){0x52, 0x54, 0, 1, (uint8_t)(i >> 8), (uint8_t)i}, 6);
    if (vlan >= 0) {
        mcf_put16(p + 12, MCF_TYPE_VLAN);
        mcf_put16(p + 14, (uint32_t)vlan);
        n += MCF_TAG;
    }
    mcf_put16(p + n, 0x88B5); /* for experiments */
    now++;
    mcf_fabric_from_host(f, i, p, n + 2 + size, now * MS);
    mcf_fabric_run(f, now * MS);
}

static void mac_of(const char *host, uint8_t out[6])
{
    const int i = at(host);
    memcpy(out, (uint8_t[]){0x52, 0x54, 0, 1, (uint8_t)(i >> 8), (uint8_t)i}, 6);
}

#define G "[global]\nversion=1\n"
#define S2 "[switches]\ns1|S\n-iface|intX\ns2|S\n-iface|intX\n"
#define H4 "[hosts]\na|A\n-iface|i\nb|B\n-iface|i\nc|C\n-iface|i\nd|D\n-iface|i\n"

static void test_example(const char *folder)
{
    enum { R10 = 0x0A000A01, STAFF1 = 0x0A000A0A, STAFF2 = 0x0A000A0B, R20 = 0x0A001401, GUEST1 = 0x0A00140A, GUEST2 = 0x0A00140B };
    static mcf_learned e[MCF_MAX_LEARNED];
    static mcf_route_entry routes[MCF_ROUTE_ROWS];
    char path[1024];
    mcf_probe r;
    snprintf(path, sizeof path, "%s/vlans.topology", folder);
    CHECK(mcf_topology_load(t, path));
    mcf_fabric_free(f);
    f = mcf_fabric_new(t, &(mcf_fabric_callbacks){to_host, to_internet, captured}, NULL, 0, 7);
    for (int i = 0; i < t->iface_count; i++)
        mcf_fabric_capture(f, i, 1);
    const int cable = at("r1.int1"), staff = at("r1.int1.10"), guests = at("r1.int1.20");
    CHECK(t->ifaces[staff].lan == t->ifaces[at("staff2")].lan && t->ifaces[guests].lan == t->ifaces[at("guest1")].lan &&
          t->ifaces[staff].lan != t->ifaces[guests].lan && t->ifaces[staff].link == t->ifaces[cable].link);
    CHECK(mcf_topology_peer(t, staff) == mcf_topology_peer(t, cable) && mcf_topology_find(t, "r1.int1.30") < 0);

    /* In a VLAN, also over the cable between the switches. The others hear nothing, not even who asks. */
    clear();
    CHECK(reaches("staff1", STAFF2));
    CHECK(tagged[at("s1.int2")] && !plain[at("s1.int2")] && tag == 10 && !tagged[at("staff2")] && plain[at("staff2")]);
    CHECK(!plain[at("guest1")] && !plain[at("guest2")] && !plain[guests] && plain[staff] && !plain[cable]);

    /* Between them, through the router: in and out by the same cable. */
    r = ping("staff1", GUEST2, 1);
    CHECK(r.state == MCF_PROBE_EXPIRED && r.from == R10);
    CHECK(reaches("staff1", GUEST2) && reaches("guest2", STAFF1) && reaches("staff2", R20) && reaches("r1", GUEST1));
    CHECK(mcf_fabric_routes(f, device("r1"), routes) == 2 && routes[0].direct && routes[1].direct && routes[1].way.iface == guests);

    /* The switch knows who is in which VLAN. */
    int n = mcf_fabric_learned(f, device("s2"), e), right = n > 0;
    for (int i = 0; i < n; i++)
        right &= e[i].vlan == (!memcmp(e[i].mac, t->ifaces[staff].mac, 6) || !memcmp(e[i].mac, t->ifaces[at("staff1")].mac, 6) ||
                                       !memcmp(e[i].mac, t->ifaces[at("staff2")].mac, 6) ? 10 : 20);
    CHECK(right);

    /* A cut cable takes both VLANs of the router along. */
    mcf_fabric_link(f, staff)->down = mcf_fabric_link(f, mcf_topology_peer(t, staff))->down = MCF_CUT;
    mcf_fabric_cut(f, now * MS);
    mcf_fabric_run(f, (now += 1000) * MS);
    CHECK(!reaches("staff1", GUEST2) && reaches("staff1", STAFF2) && !mcf_fabric_routes(f, device("r1"), routes));
}

static void test_frames(void)
{
    uint8_t b[6], c[6];
    /* Two VLANs, one trunk, and a VM on another. */
    start(G S2 H4 "[links]\na.i|s1.intX|vlan=10\nb.i|s2.intX|vlan=10\nc.i|s2.intX|vlan=20\ns1.intX|s2.intX|trunk=all\nd.i|s1.intX|trunk=10,20\n");
    mac_of("b", b);
    mac_of("c", c);
    send("a", everyone, -1, 100);
    CHECK(got[at("b")] == 1 && !got[at("c")] && got[at("d")] == 1 && tagged[at("d")] == 1 && tag == 10 && !tagged[at("b")]);
    clear();
    send("d", everyone, 20, 100);
    CHECK(got[at("c")] == 1 && !got[at("a")] && !got[at("b")] && length == 14 + 100 && last[14] == 0x5A);
    clear();
    send("d", everyone, 30, 100); /* not in the list */
    send("d", everyone, -1, 100); /* that is VLAN 1, which is not either */
    send("d", everyone, 4095, 100);
    send("a", everyone, 20, 100); /* it cannot get into another VLAN */
    send("a", c, 20, 100);
    CHECK(!got[at("a")] && !got[at("b")] && !got[at("c")]);
    send("b", everyone, -1, 60); /* now its port is known, but only in its own VLAN */
    clear();
    send("a", b, -1, 60);
    CHECK(got[at("b")] == 1 && !got[at("d")]);
    clear();
    send("d", b, 20, 60);
    CHECK(!got[at("b")] && got[at("c")] == 1); /* unknown there, so everybody in VLAN 20 gets it */

    /* A tag does not count for the MTU. */
    clear();
    send("a", b, -1, 1500);
    CHECK(got[at("b")] == 1 && length == 1514);
    send("a", b, -1, 1501);
    CHECK(got[at("b")] == 1);
    send("d", b, 10, 1500);
    CHECK(got[at("b")] == 2 && length == 1514);
    start(G "mtu=9000\n" S2 H4 "[links]\na.i|s1.intX|vlan=10\nb.i|s2.intX|vlan=10\nd.i|s2.intX|trunk=all\ns1.intX|s2.intX|trunk=all\n");
    send("a", everyone, -1, 9000);
    CHECK(got[at("b")] == 1 && got[at("d")] == 1);
    send("d", everyone, 10, 9000);
    CHECK(got[at("b")] == 2 && got[at("a")] == 1);

    /* VLAN 1 has no tags on a trunk, but a sender may write one, or an empty one. */
    start(G S2 H4 "[links]\na.i|s1.intX\nb.i|s2.intX|vlan=1\nd.i|s2.intX|trunk=all\ns1.intX|s2.intX|trunk=1,10\n");
    send("a", everyone, -1, 100);
    send("d", everyone, 0, 100);
    send("d", everyone, 1, 100);
    CHECK(got[at("b")] == 3 && got[at("a")] == 2 && got[at("d")] == 1 && !tagged[at("a")] && !tagged[at("s1.int2")]);

    /* Without any VLANs, a switch passes on what it does not understand, as before. */
    start(G S2 H4 "[links]\na.i|s1.intX\nb.i|s2.intX\ns1.intX|s2.intX\n");
    send("a", everyone, 10, 100);
    CHECK(got[at("b")] == 1 && tagged[at("b")] == 1 && !t->has_vlans[device("s1")]);

    /* Before trunks: a cable between the switches for each VLAN, which is no loop. */
    start(G S2 H4 "[links]\na.i|s1.intX|vlan=10\nb.i|s2.intX|vlan=10\nc.i|s2.intX|vlan=20\nd.i|s1.intX|vlan=20\ns1.intX|s2.intX|vlan=10\ns1.intX|s2.intX|vlan=20\n");
    send("a", everyone, -1, 100);
    send("d", everyone, -1, 100);
    CHECK(got[at("b")] == 1 && got[at("c")] == 1 && !got[at("a")] && !got[at("d")]);
}

static void test_routers(void)
{
    /* An own address, VLANs, and another router on the same cable; between two routers it needs no switch. */
#define R(links) G S2 "[routers]\nr1|R\n-iface|i|address=10.0.1.1/24\n-iface|i.10|address=10.0.10.1/24|dhcp=server\n-iface|i.20|address=10.0.20.1/24\n" \
    "r2|R\n-iface|j\n-iface|j.10|address=10.0.10.2/24\n-iface|k|address=10.0.99.1/24\n" \
    "[test-hosts]\nx|X\n-iface|i|address=10.0.99.10/24\ny|Y\n-iface|i|address=10.0.20.10/24\nz|Z\n-iface|i|address=10.0.1.10/24\n[links]\nx.i|r2.k\n" links
    start(R("r1.i|s1.intX|trunk=all\nr2.j|s1.intX|trunk=10|delay=5ms\ny.i|s1.intX|vlan=20\nz.i|s1.intX\n"));
    CHECK(reaches("x", 0x0A00140A) && reaches("y", 0x0A00630A) && reaches("z", 0x0A00630A) && reaches("x", 0x0A00010A));
    CHECK(ping("y", 0x0A00630A, 2).from == 0x0A000A02);
    start(R("r1.i|r2.j|trunk=all\ny.i|s1.intX\n"));
    CHECK(reaches("x", 0x0A001401) && !reaches("x", 0x0A00140A));
    /* Without a trunk, the router's VLANs are not connected to anything. */
    start(R("r1.i|s1.intX\nr2.j|s1.intX|vlan=10\ny.i|s1.intX|vlan=20\nz.i|s1.intX\n"));
    CHECK(reaches("z", 0x0A000101) && !reaches("y", 0x0A001401) && !reaches("x", 0x0A000101) && t->ifaces[at("r1.i.10")].link < 0);
    start(R("r1.i|s1.intX|trunk=10\ny.i|s1.intX|vlan=20\nz.i|s1.intX\n"));
    CHECK(!reaches("y", 0x0A001401) && !reaches("z", 0x0A000101));

    /* A DHCP server for one VLAN, which knows the smallest MTU there. */
#define D(more) G S2 H4 "[routers]\nr1|R\n-iface|i\n-iface|i.10|address=10.0.10.1/24|dhcp=server\n-iface|i.20|address=10.0.20.1/24|dhcp=server\n-reserve|b.i|10.0.20.9\n[links]\n" \
    "r1.i|s1.intX|trunk=all\na.i|s1.intX|vlan=10\nb.i|s2.intX|vlan=20\ns1.intX|s2.intX|trunk=all|mtu=1400\n" more
    for (int k = 0; k < 2; k++) {
        uint8_t p[342] = {0}, *m = p + 42;
        start(D(""));
        memcpy(m, "\1\1\6", 3);
        m[10] = 0x80;
        memcpy(m + 28, "\x52\x54\0\0\0\x01", 6);
        memcpy(m + 236, "\x63\x82\x53\x63\x35\1\1\xFF", 8);
        mcf_ip_header(p, everyone, m + 28, MCF_UDP, 0, 0xFFFFFFFF, 308);
        mcf_put16(p + 34, 68);
        mcf_put16(p + 36, 67);
        mcf_put16(p + 38, 308);
        mcf_fabric_from_host(f, at(k ? "b" : "a"), p, sizeof p, now * MS);
        CHECK(got[at(k ? "b" : "a")] == 1 && !got[at(k ? "a" : "b")] && !mcf_tag_size(last, length));
        CHECK(k ? mcf_get32(last + 42 + 16) == 0x0A001409 : mcf_get32(last + 42 + 16) >> 8 == 0x0A000A);
        int mtu = 0;
        for (uint8_t *o = last + 42 + 240; o < last + length && *o != 255; o += 2 + o[1])
            if (*o == 26)
                mtu = mcf_get16(o + 2);
        CHECK(mtu == 1400); /* a cable that this VLAN uses, even if nobody is there now */
    }
    start(G S2 "[routers]\nr1|R\n-iface|i|address=10.0.1.1/24\n-iface|w|nat\n-iface|i.10|address=10.0.10.1/24\n[test-hosts]\nx|X\n-iface|i|address=10.0.10.10/24\n[links]\nr1.i|s1.intX|trunk=all\nx.i|s1.intX|vlan=10\n"
            "[egress]\nr1.i.10|default|1\nx.i|r1.i.10|2\n");
    mcf_egress_status cost;
    CHECK(reaches("x", 0x0A000A01) && mcf_book_rule(mcf_fabric_egress(f), 0, &cost) && cost.bytes == 84);
    CHECK(mcf_fabric_address(f, "r1.i.10") == 0x0A000A01);
}

static void test_mistakes(void)
{
#define ONE(x) G S2 H4 "[routers]\nr|R\n-iface|i|address=10.0.0.1/24\n" x
    bad(ONE("-iface|i.1|address=10.0.1.1/24\n"), "not a VLAN of an interface");
    bad(ONE("-iface|i.4095|address=10.0.1.1/24\n"), "not a VLAN of an interface");
    bad(ONE("-iface|i.x|address=10.0.1.1/24\n"), "not a VLAN of an interface");
    bad(ONE("-iface|i.10.2|address=10.0.1.1/24\n"), "not a VLAN of an interface");
    bad(ONE("-iface|j.10|address=10.0.1.1/24\n"), "must come after");
    bad(ONE("-iface|w|nat\n-iface|w.10|address=10.0.1.1/24\n"), "must come after");
    bad(ONE("-iface|i.10\n"), "needs an address");
    bad(ONE("-iface|i.10|nat\n"), "cannot provide internet");
    bad(ONE("-iface|i.10|address=10.0.1.1/24\n-iface|i.10|address=10.0.2.1/24\n"), "already has an interface");
    bad(ONE("-iface|j\n"), "line 20: a router interface needs either");
    bad(ONE("-iface|i.10|address=10.0.0.2/24\n"), "overlaps");
    bad(ONE("-iface|i.10|address=10.0.1.1/24\n[links]\nr.i.10|s1.intX\n"), "link 'r.i'");
    bad(ONE("[links]\nr.i|s1.intX|vlan=0\n"), "write a VLAN like");
    bad(ONE("[links]\nr.i|s1.intX|vlan=4095\n"), "write a VLAN like");
    bad(ONE("[links]\nr.i|s1.intX|vlan=10x\n"), "write a VLAN like");
    bad(ONE("[links]\nr.i|s1.intX|vlan=10|vlan=20\n"), "either one");
    bad(ONE("[links]\nr.i|s1.intX|vlan=10|trunk=all\n"), "either one");
    bad(ONE("[links]\nr.i|s1.intX|trunk=\n"), "write a trunk like");
    bad(ONE("[links]\nr.i|s1.intX|trunk=10,\n"), "write a trunk like");
    bad(ONE("[links]\nr.i|s1.intX|trunk=10-20\n"), "write a trunk like");
    bad(ONE("[links]\nr.i|s1.intX|trunk=123456789012\n"), "write a trunk like");
    bad(ONE("[links]\na.i|b.i|vlan=10\n"), "for a link to a switch");
    bad(ONE("[links]\nr.i|b.i|trunk=all\n"), "a trunk joins");
    bad(ONE("[test-hosts]\ne|E\n-iface|i|address=10.0.0.9/24\n[links]\ne.i|s1.intX|trunk=all\n"), "cannot use a trunk");
    bad(ONE("[links]\ns1.intX|s2.intX|trunk=all\ns1.intX|s2.intX|trunk=10\n"), "loop");
    bad(ONE("[links]\ns1.intX|s2.intX|trunk=20,30\ns1.intX|s2.intX|vlan=30\n"), "loop");
    bad(ONE("[links]\ns1.intX|s2.intX|trunk=all\ns1.intX|s2.intX\n"), "loop");
    static char many[4096];
    size_t n = (size_t)snprintf(many, sizeof many, "%s", ONE("[links]\n"));
    for (int i = 0; i < MCF_MAX_VLANS; i++)
        n += (size_t)snprintf(many + n, sizeof many - n, "s1.intX|s2.intX|vlan=%d\n", i + 2);
    bad(many, "more than 64 VLANs");
}

/* Random trees of switches. Who hears a broadcast must be the same as who is said to share a network. */
static void test_random(void)
{
    enum { SWITCHES = 6, HOSTS = 12, TRIES = 1500 };
    static char text[8192];
    int shared = 0, apart = 0, wrong = 0;
    srand(3);
    for (int k = 0; k < TRIES; k++) {
        size_t n = (size_t)snprintf(text, sizeof text, G "[switches]\n");
#define ADD(...) n += (size_t)snprintf(text + n, sizeof text - n, __VA_ARGS__)
        for (int i = 0; i < SWITCHES; i++)
            ADD("s%d|S\n-iface|intX\n", i);
        ADD("[hosts]\n");
        for (int i = 0; i < HOSTS; i++)
            ADD("h%d|H\n-iface|i\n", i);
        ADD("[links]\n");
        static const char *const kinds[] = {"", "|trunk=all", "|trunk=10,20", "|trunk=1,20", "|vlan=10", "|trunk=all", "|trunk=20,30"},
                         *const ports[] = {"", "|vlan=10", "|vlan=20", "|vlan=30"};
        for (int i = 1; i < SWITCHES; i++)
            ADD("s%d.intX|s%d.intX%s\n", i, rand() % i, kinds[rand() % 7]);
        for (int i = 0; i < HOSTS; i++)
            ADD("h%d.i|s%d.intX%s\n", i, rand() % SWITCHES, ports[rand() % 4]);
        start(text);
        for (int i = 0; i < HOSTS; i++) {
            char name[8];
            snprintf(name, sizeof name, "h%d", i);
            clear();
            send(name, everyone, -1, 50);
            for (int x = 0; x < t->iface_count; x++) {
                if (t->devices[t->ifaces[x].device].type != MCF_HOST || x == at(name))
                    continue;
                const int same = t->ifaces[x].lan == t->ifaces[at(name)].lan;
                wrong += got[x] != same || (same && !mcf_link_in_lan(t, t->ifaces[x].link, t->ifaces[at(name)].lan));
                same ? shared++ : apart++;
            }
        }
    }
    CHECK(!wrong && shared > 10000 && apart > 10000);
}

/* Broken and random tags. They must not get anywhere that VLAN 10 is not. */
static void test_hostile(void)
{
    start(G S2 H4 "[routers]\nr|R\n-iface|i\n-iface|i.10|address=10.0.10.1/24\n[links]\nr.i|s1.intX|trunk=all\na.i|s1.intX|trunk=10\nb.i|s2.intX|vlan=20\nc.i|s2.intX|trunk=all\ns1.intX|s2.intX|trunk=all\n");
    srand(5);
    for (int i = 0; i < 200000; i++) {
        const size_t n = (size_t)(rand() % (i % 4 ? 70 : 20));
        uint8_t *p = malloc(n + 1); /* just large enough, for tools that notice more */
        for (size_t k = 0; k < n; k++)
            p[k] = (uint8_t)(k < 6 && i % 3 ? 255 : rand());
        if (n >= 14 && i % 5)
            mcf_put16(p + 12, MCF_TYPE_VLAN);
        if (n >= 18 && i % 2)
            mcf_put16(p + 14, i % 7 ? 10 : (uint32_t)rand());
        if (n >= 18 && i % 6)
            mcf_put16(p + 16, i % 4 ? MCF_TYPE_ARP : MCF_TYPE_VLAN);
        now++;
        mcf_fabric_from_host(f, at(i % 11 ? "a" : "c"), p, n, now * MS);
        mcf_fabric_run(f, now * MS);
        free(p);
        if (!(i % 11)) /* c may send to all */
            got[at("b")] = 0;
        else if (got[at("b")])
            break;
    }
    CHECK(!got[at("b")] && got[at("c")] > 1000);
}

int main(int argc, char **argv)
{
    t = malloc(sizeof *t);
    if (argc != 2 || !t)
        return 2;
    test_example(argv[1]);
    test_frames();
    test_routers();
    test_mistakes();
    test_random();
    test_hostile();
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
