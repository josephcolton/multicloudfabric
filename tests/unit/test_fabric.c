/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sends packets through small-network.topology with a simulated clock. */
#ifndef _WIN32
#define _DEFAULT_SOURCE
#include <sys/mman.h>
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"
#include "network/routing.h"

enum { DNS = 0xC0000203, CLIENT = 0, SERVER, OTHER, HOSTS, MS = 1000000 };

typedef struct { uint8_t data[MCF_ETH_MAX]; size_t length; int iface; } packet;
static packet last[HOSTS], internet;
static int received[HOSTS], internet_count, ifaces[HOSTS];
static mcf_topology *t;
static mcf_fabric *f;
static int64_t now = 1000;
static const uint8_t macs[HOSTS][6] = {{0x52, 0x54, 0, 0, 0, 1}, {0x52, 0x54, 0, 0, 0, 2},
                                       {0x52, 0x54, 0, 0, 0, 3}};
static const uint8_t everyone[6] = {255, 255, 255, 255, 255, 255};
static uint8_t gateway[2][6]; /* the router's MAC on the server's and client's LAN */

enum { KEEP = 64 };
static packet all[KEEP]; /* for the client, while keep_all is on */
static int all_count, keep_all;
static uint8_t whole[70000]; /* what a packet carried that came in pieces */

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context;
    for (int i = 0; i < HOSTS; i++)
        if (ifaces[i] == iface) {
            memcpy(last[i].data, frame, n);
            last[i].length = n;
            received[i]++;
            if (keep_all && i == CLIENT && all_count < KEEP) {
                memcpy(all[all_count].data, frame, n);
                all[all_count++].length = n;
            }
        }
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context;
    internet.iface = device;
    memcpy(internet.data, frame, n);
    internet.length = n;
    internet_count++;
    if (keep_all) {
        CHECK(!mcf_checksum(mcf_sum(0, frame + 14, 20)) && n == 14u + mcf_get16(frame + 16));
        memcpy(whole + (size_t)(mcf_get16(frame + 20) & 0x1FFF) * 8, frame + 34, n - 34);
    }
}

/* Memory whose end is followed by a page that must not be touched, so that
 * reading past the end of a packet crashes the test. */
static uint8_t *guarded_end(void)
{
#ifdef _WIN32
    DWORD old;
    uint8_t *m = VirtualAlloc(NULL, 131072, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return m && VirtualProtect(m + 65536, 65536, PAGE_NOACCESS, &old) ? m + 65536 : NULL;
#else
    uint8_t *m = mmap(NULL, 131072, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return m != MAP_FAILED && mprotect(m + 65536, 65536, PROT_NONE) == 0 ? m + 65536 : NULL;
#endif
}

static int captures;
static void captured(void *context, int iface, const uint8_t *frame, size_t n, int64_t at)
{
    (void)context, (void)iface, (void)frame, (void)n, (void)at;
    captures++;
}

static void clear(void)
{
    memset(received, 0, sizeof received);
    internet_count = 0;
}

static void send(int host, const uint8_t *frame, size_t n)
{
    mcf_fabric_from_host(f, ifaces[host], frame, n, now * MS);
}

static size_t arp(uint8_t *p, int host, int operation, uint32_t sender, uint32_t target)
{
    memset(p, 0, 60);
    memcpy(p, everyone, 6);
    memcpy(p + 6, macs[host], 6);
    mcf_put16(p + 12, MCF_TYPE_ARP);
    memcpy(p + 14, "\0\1\x08\0\6\4", 6);
    mcf_put16(p + 20, (uint32_t)operation);
    memcpy(p + 22, macs[host], 6);
    mcf_put32(p + 28, sender);
    mcf_put32(p + 38, target);
    return 60;
}

/* Checksums over the whole packet, as a receiver would compute them. */
static int intact(const uint8_t *p, size_t n)
{
    size_t total = mcf_get16(p + 16), l4 = total - 20;
    if (total + 14 > n || mcf_checksum(mcf_sum(0, p + 14, 20)) != 0)
        return 0;
    if (p[23] == MCF_ICMP)
        return mcf_checksum(mcf_sum(0, p + 34, l4)) == 0;
    return (p[23] == MCF_UDP && !mcf_get16(p + 40)) ||
           mcf_checksum(mcf_sum((uint32_t)(p[23] + l4), p + 26, 8 + l4)) == 0;
}

static size_t ip(uint8_t *p, int host, const uint8_t *to, uint8_t protocol, uint32_t source,
                 uint32_t dest, uint16_t port, size_t payload)
{
    memset(p, 0x5A, 34 + payload);
    mcf_ip_header(p, to, macs[host], protocol, source, dest, payload);
    if (protocol == MCF_ICMP) {
        mcf_put32(p + 34, 0x08000000);
        mcf_put16(p + 36, mcf_checksum(mcf_sum(0, p + 34, payload)));
    } else if (protocol == MCF_UDP || protocol == MCF_TCP) {
        size_t check = protocol == MCF_UDP ? 40 : 50;
        mcf_put16(p + 34, 5555);
        mcf_put16(p + 36, port);
        if (protocol == MCF_UDP)
            mcf_put16(p + 38, (uint32_t)payload);
        mcf_put16(p + check, 0);
        mcf_put16(p + check, mcf_checksum(mcf_sum((uint32_t)(protocol + payload), p + 26, 8 + payload)));
    }
    return 34 + payload;
}

/* Sends a DHCP message and returns the type of the reply, or 0. */
static int dhcp(int host, int type, uint32_t wanted, uint32_t server, uint32_t *address)
{
    uint8_t p[400] = {0}, *m = p + 42, *o = m + 240;
    m[0] = m[1] = 1;
    m[2] = 6;
    m[10] = 0x80;
    memcpy(m + 28, macs[host], 6);
    memcpy(m + 236, "\x63\x82\x53\x63", 4);
    *o++ = 53, *o++ = 1, *o++ = (uint8_t)type;
    if (wanted)
        *o++ = 50, *o++ = 4, mcf_put32(o, wanted), o += 4;
    if (server)
        *o++ = 54, *o++ = 4, mcf_put32(o, server), o += 4;
    *o = 255;
    mcf_ip_header(p, everyone, macs[host], MCF_UDP, 0, 0xFFFFFFFF, 308);
    mcf_put16(p + 34, 68);
    mcf_put16(p + 36, 67);
    mcf_put16(p + 38, 308);
    received[host] = 0;
    send(host, p, 342);
    if (!received[host])
        return 0;
    CHECK(intact(last[host].data, last[host].length) && mcf_get16(last[host].data + 36) == 68);
    if (address)
        *address = mcf_get32(last[host].data + 42 + 16);
    return last[host].data[42 + 242];
}

static void start(void)
{
    mcf_fabric_callbacks callbacks = {to_host, to_internet, captured};
    mcf_fabric_free(f);
    f = mcf_fabric_new(t, &callbacks, NULL, DNS, 7);
    clear();
}

/* Damaged and hostile packets do nothing worse than disappear. */
static void hostile(uint8_t *end)
{
    uint8_t p[1600];
    size_t n;
    srand(1);
    for (int i = 0; end && i < 300000; i++) {
        int host = i % HOSTS;
        n = i % 5 == 0 ? arp(p, host, 1 + i % 2, (uint32_t)rand(), 0xC0A80001)
                       : ip(p, host, gateway[host != CLIENT ? 0 : 1], (uint8_t)(i % 3 ? MCF_UDP : rand()),
                            0xC0A80164, i % 2 ? 0xC0A80101 : 0xC0A8000A,
                            (uint16_t)(i % 7 ? 67 : 53), 8 + (size_t)(rand() % 500));
        for (int k = rand() % 6; k > 0; k--)
            p[12 + (size_t)rand() % (n - 12)] = (uint8_t)rand();
        if (n >= 34 && i % 2)  { /* correct the header, so more code is reached */
            mcf_put16(p + 24, 0);
            size_t header = (size_t)(p[14] & 15) * 4;
            if (14 + header <= n)
                mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, header)));
        }
        if (rand() % 4 == 0)
            n = (size_t)rand() % (n + 1);
        memcpy(end - n, p, n);
        send(host, end - n, n);
        mcf_fabric_from_internet(f, internet.iface, end - n, n, now * MS);
        if (i % 100 == 0)
            mcf_fabric_tick(f, (now += 300) * MS), mcf_fabric_run(f, now * MS);
    }
}

/* Runs the simulated clock until something reaches the host. Returns how long
 * that took in microseconds, or -1. */
static int64_t arrival(int host)
{
    int64_t start_ns = now * MS;
    received[host] = 0;
    while (mcf_fabric_next(f) != INT64_MAX) {
        int64_t due = mcf_fabric_next(f);
        mcf_fabric_run(f, due);
        if (received[host])
            return (due - start_ns) / 1000;
    }
    return -1;
}

static void test_links(void)
{
    uint8_t p[1600];
    size_t n;
    start();
    /* 5 ms each way between the server and its switch, at 10 Mbps. */
    mcf_pipe *up = mcf_fabric_link(f, ifaces[SERVER]);
    CHECK(mcf_settings_apply(&up->settings, "delay=5ms") &&
          mcf_settings_apply(&up->settings, "bandwidth=10mbps"));
    CHECK(!mcf_settings_apply(&up->settings, "delay=5") && !mcf_settings_apply(&up->settings, "x=1ms"));
    n = ip(p, SERVER, macs[OTHER], MCF_UDP, 0xC0A8000A, 0xC0A80064, 9, 966); /* 1000 bytes: 0.8 ms */
    mcf_fabric_capture(f, ifaces[OTHER], 1);
    send(SERVER, p, n);
    send(SERVER, p, n);
    CHECK(arrival(OTHER) == 5800 && arrival(OTHER) == 6600 && captures == 2 && up->passed == 2);
    CHECK(up->bytes == 2000 && up->delayed_us == 5800 + 6600);

    /* A burst fills the queue to 100 ms of traffic; the rest is dropped. */
    now += 1000;
    for (int i = 0; i < 1000; i++)
        send(SERVER, p, n);
    CHECK(up->dropped > 860 && up->dropped < 880);

    /* Cutting the link drops what is on its way. */
    clear();
    up->down = 1;
    now += 1000;
    mcf_fabric_run(f, now * MS);
    CHECK(!received[OTHER] && up->dropped == 1000);
    up->down = 0;

    /* Other queue limits. Each frame takes 0.8 ms, so 400 ms holds 500 of them
     * besides the one being sent. */
    static const struct { const char *setting; int delivered; } queues[] = {
        {"queue=400ms", 501}, {"queue=10ms", 13}, {"queue=100ms", 126}};
    for (int i = 0; i < 3; i++) {
        CHECK(mcf_settings_apply(&up->settings, queues[i].setting));
        clear();
        now += 1000;
        for (int k = 0; k < 1000; k++)
            send(SERVER, p, n);
        now += 1000;
        mcf_fabric_run(f, now * MS);
        CHECK(received[OTHER] == queues[i].delivered);
    }

    /* The queue limit does not cut off a long delay. */
    CHECK(mcf_settings_apply(&up->settings, "delay=900ms"));
    now += 1000;
    send(SERVER, p, n);
    CHECK(arrival(OTHER) == 900800);

    /* 20% loss, and jitter that never reorders. */
    now += 1000;
    memset(&up->settings, 0, sizeof up->settings);
    CHECK(mcf_settings_apply(&up->settings, "loss=20%") && mcf_settings_apply(&up->settings, "delay=20ms") &&
          mcf_settings_apply(&up->settings, "jitter=10ms"));
    clear();
    int64_t previous = -1, least = 99999, most = 0;
    for (int i = 0; i < 20000; i++, now += 50) {
        send(SERVER, p, n);
        int before = received[OTHER];
        int64_t due = mcf_fabric_next(f);
        if (due == INT64_MAX)
            continue;
        mcf_fabric_run(f, due);
        CHECK(received[OTHER] == before + 1 && due >= previous);
        previous = due;
        int64_t us = (due - now * MS) / 1000;
        least = us < least ? us : least;
        most = us > most ? us : most;
    }
    CHECK(received[OTHER] > 15700 && received[OTHER] < 16300 && up->lost + (uint64_t)received[OTHER] == 20000);
    CHECK(least >= 10000 && least < 10100 && most <= 30000 && most > 29900);
}

/* The delay has the mean and the spread that were set, however close together
 * the frames are, and they stay in order without being held back. */
static void test_jitter(void)
{
    static const struct { const char *settings; int64_t gap; double mean, jitter; } cases[] = {
        {"delay=50ms|jitter=20ms", 10000, 50, 20},
        {"delay=50ms|jitter=20ms", 1000000, 50, 20},
        {"delay=50ms|jitter=20ms", 39000000, 50, 20},
        {"delay=50ms|jitter=20ms", 41000000, 50, 20},
        {"delay=80ms|jitter=10ms|bandwidth=50mbps", 300000, 80.16, 10},
        {"delay=5ms|jitter=5ms", 1000000, 5, 5},
    };
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
        mcf_shaper s;
        mcf_pipe pipe = {0};
        uint8_t frame[1000] = {0};
        char text[100], *rest = text;
        snprintf(text, sizeof text, "%s", cases[c].settings);
        for (char *end; rest; rest = end) {
            if ((end = strchr(rest, '|')))
                *end++ = 0;
            CHECK(mcf_settings_apply(&pipe.settings, rest));
        }
        mcf_shaper_init(&s, 5 + c);
        const double from = cases[c].mean - cases[c].jitter, width = 2 * cases[c].jitter;
        /* 2000 seconds, or at least 200,000 frames */
        int64_t count = 2000000000000 / cases[c].gap, previous = -1, part[4] = {0};
        count = count < 200000 ? 200000 : count > 20000000 ? 20000000 : count;
        double sum = 0, squares = 0;
        int wrong = 0;
        for (int64_t i = 0, at = 0; i < count; i++, at += cases[c].gap) {
            CHECK(!mcf_shaper_push(&s, &pipe, 0, frame, sizeof frame, at));
            mcf_shaped_frame *f = mcf_shaper_pop(&s, INT64_MAX - 1);
            CHECK(f);
            const double ms = (double)(f->due - at) / 1e6;
            wrong += f->due <= previous || ms < from - 0.001 || ms > from + width + 0.001;
            previous = f->due;
            sum += ms;
            squares += (ms - cases[c].mean) * (ms - cases[c].mean);
            const int k = (int)((ms - from) / width * 4);
            part[k < 0 ? 0 : k > 3 ? 3 : k]++;
            free(f);
        }
        const double n = (double)count, spread = squares / n / (cases[c].jitter * cases[c].jitter / 3);
        CHECK(!wrong);
        CHECK(sum / n > cases[c].mean - 0.04 * cases[c].jitter && sum / n < cases[c].mean + 0.04 * cases[c].jitter);
        CHECK(spread > 0.95 && spread < 1.05);
        for (int k = 0; k < 4; k++)
            CHECK((double)part[k] > 0.23 * n && (double)part[k] < 0.27 * n);
        mcf_shaper_free(&s);
    }
}

static void test_backbone(void)
{
    enum { SOURCE = 0, RELAY, DEST };
    static const uint32_t address[3] = {0x0A01000A, 0x0A02000A, 0x0A03000A};
    static const char *const names[3] = {"source", "relay", "dest"};
    static const char *const regions[3] = {"aws.ap-south-2", "azure.qatarcentral", "gcp.me-central1"};
    uint8_t p[1600], mac[3][6];
    uint32_t given;
    int region[3];
    for (int i = 0; i < 3; i++) {
        ifaces[i] = mcf_topology_find(t, names[i]);
        region[i] = mcf_topology_region(t, regions[i]);
        memcpy(mac[i], t->ifaces[region[i]].mac, 6);
    }
    start();
    for (int i = 0; i < 3; i++) {
        CHECK(dhcp(i, 1, 0, 0, &given) == 2 && given == address[i]);
        send(i, p, arp(p, i, 1, address[i], address[i] - 9));
    }

    /* One way: 98 bytes at 5 Mbps take 156 us, plus half of a 150 ms round trip. */
    now += 1000;
    size_t n = ip(p, SOURCE, mac[SOURCE], MCF_ICMP, address[SOURCE], address[DEST], 0, 64);
    send(SOURCE, p, n);
    int64_t took = arrival(DEST);
    CHECK(took == 75156 && last[DEST].data[22] == 63 && intact(last[DEST].data, last[DEST].length));
    CHECK(!memcmp(last[DEST].data + 6, mac[DEST], 6));

    /* Another region's gateway is as far away as that region: a round trip. */
    now += 1000;
    send(SOURCE, p, ip(p, SOURCE, mac[SOURCE], MCF_ICMP, address[SOURCE], address[RELAY] - 9, 0, 64));
    took = arrival(SOURCE);
    CHECK(took == 50873 && /* 50.56 ms, and 156.8 us twice */
          last[SOURCE].data[34] == 0 &&
          mcf_get32(last[SOURCE].data + 26) == address[RELAY] - 9);
    clear();
    send(SOURCE, p, ip(p, SOURCE, mac[SOURCE], MCF_ICMP, address[SOURCE], address[SOURCE] - 9, 0, 64));
    CHECK(received[SOURCE] == 1); /* its own gateway answers at once */

    /* traceroute: the first hop is the region's own gateway, at once. */
    clear();
    n = ip(p, SOURCE, mac[SOURCE], MCF_UDP, address[SOURCE], address[DEST], 33434, 40);
    p[22] = 1;
    mcf_put16(p + 24, 0);
    mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, 20)));
    send(SOURCE, p, n);
    CHECK(received[SOURCE] == 1 && last[SOURCE].data[34] == 11 &&
          mcf_get32(last[SOURCE].data + 26) == address[SOURCE] - 9);
    /* Another region's gateway answers from its own address, after the delay. */
    now += 1000;
    send(SOURCE, p, ip(p, SOURCE, mac[SOURCE], MCF_UDP, address[SOURCE], address[RELAY] - 9, 33434, 40));
    took = arrival(SOURCE);
    CHECK(took > 50560 && took < 51000 && last[SOURCE].data[34] == 3 && last[SOURCE].data[35] == 3 &&
          mcf_get32(last[SOURCE].data + 26) == address[RELAY] - 9);

    /* Changing one path while running leaves the others alone. */
    now += 1000;
    CHECK(mcf_settings_apply(&mcf_fabric_path(f, region[SOURCE], region[DEST])->settings, "rtt=200ms"));
    send(SOURCE, p, n = ip(p, SOURCE, mac[SOURCE], 47, address[SOURCE], address[DEST], 0, 64));
    CHECK(arrival(DEST) == 100156 && last[DEST].data[23] == 47);
    now += 1000;
    send(DEST, p, ip(p, DEST, mac[DEST], 47, address[DEST], address[SOURCE], 0, 64));
    CHECK(arrival(SOURCE) == 75156);

    /* Regions have no internet access unless 'nat' says so. */
    clear();
    now += 1000;
    n = ip(p, SOURCE, mac[SOURCE], MCF_TCP, address[SOURCE], 0x01010101, 80, 20);
    send(SOURCE, p, n);
    CHECK(!internet_count && received[SOURCE] == 1 && last[SOURCE].data[34] == 3);
    t->ifaces[region[SOURCE]].nat = 1;
    send(SOURCE, p, n = ip(p, SOURCE, mac[SOURCE], MCF_TCP, address[SOURCE], 0x01010101, 80, 20));
    CHECK(internet_count == 1);
    send(RELAY, p, ip(p, RELAY, mac[RELAY], MCF_TCP, address[RELAY], 0x01010101, 80, 20));
    CHECK(internet_count == 1);

    /* An address with nobody there: the far gateway reports it, after the
     * trip there, three tries and the trip back. */
    now += 1000;
    send(SOURCE, p, ip(p, SOURCE, mac[SOURCE], MCF_ICMP, address[SOURCE], address[RELAY] + 1, 0, 64));
    clear();
    for (int i = 0; i < 50; i++) {
        mcf_fabric_run(f, (now += 100) * MS);
        mcf_fabric_tick(f, now * MS);
    }
    CHECK(received[SOURCE] == 1 && last[SOURCE].data[34] == 3 && last[SOURCE].data[35] == 1 &&
          mcf_get32(last[SOURCE].data + 26) == address[RELAY] - 9);
}

/* A ping from a test host. Returns the round trip in microseconds, or -1. */
static int probe_port; /* 0 for a ping */
static int64_t probe(const char *from, uint32_t to, int ttl, mcf_probe *result)
{
    int device = 0;
    while (device < t->device_count - 1 && strcmp(t->devices[device].name, from) != 0)
        device++;
    mcf_fabric_probe(f, device, to, ttl, probe_port, now * MS);
    for (int i = 0; i < 100 && mcf_fabric_probe_result(f).state == MCF_PROBE_WAITING; i++) {
        mcf_fabric_run(f, (now += 100) * MS);
        mcf_fabric_tick(f, now * MS);
    }
    now += 1000;
    *result = mcf_fabric_probe_result(f);
    return result->state == MCF_PROBE_WAITING ? -1 : result->time_ns / 1000;
}

static int hop(const char *from, uint32_t to, int ttl, uint32_t expected)
{
    mcf_probe r;
    probe(from, to, ttl, &r);
    return r.state == (expected == to ? MCF_PROBE_REPLY : MCF_PROBE_EXPIRED) && r.from == expected;
}

#define LAN(n) "-iface|lan|address=10.0." #n ".1/24|dhcp=server\n"
#define TRIANGLE(routing, nat, links) "[global]\nversion=1\n" routing "\n[routers]\n" \
    "r1|R\n" LAN(1) "-iface|a|address=10.0.12.1/30\n-iface|b|address=10.0.13.1/30\n" \
    "r2|R\n" LAN(2) "-iface|a|address=10.0.12.2/30\n-iface|b|address=10.0.23.1/30\n" \
    "r3|R\n" LAN(3) "-iface|a|address=10.0.13.2/30\n-iface|b|address=10.0.23.2/30\n" nat \
    "[switches]\ns1|S\n-iface|intX\n[hosts]\nclient|C\n-iface|int1\nserver|S\n-iface|int1\nother|O\n-iface|int1\n" \
    "[echo-hosts]\ne1|E\n-iface|int1|address=10.0.1.10/24\n" \
    "[links]\nr1.lan|s1.intX\nclient.int1|s1.intX\ne1.int1|s1.intX\nserver.int1|r2.lan\nother.int1|r3.lan\n" links

static void lab(const char *text)
{
    int ok = mcf_topology_parse(t, text);
    CHECK(ok);
    if (!ok) {
        puts(t->error);
        exit(1);
    }
    ifaces[CLIENT] = mcf_topology_find(t, "client");
    ifaces[SERVER] = mcf_topology_find(t, "server");
    ifaces[OTHER] = mcf_topology_find(t, "other");
    start();
}

static int device_named(const char *name)
{
    int d = 0;
    while (d < t->device_count - 1 && strcmp(t->devices[d].name, name) != 0)
        d++;
    return d;
}

/* Is this row, with the interface's name, in the device's routing table? */
static int has_route(const char *device, uint32_t network, const char *iface, uint32_t via, int hops,
                     uint64_t delay, uint64_t bandwidth)
{
    static mcf_route_entry e[MCF_MAX_IFACES + 1];
    int count = mcf_fabric_routes(f, device_named(device), e), found = 0;
    for (int i = 0; i < count; i++)
        found += e[i].network == network && e[i].way.via == via && e[i].hops == hops &&
                 e[i].delay_us == delay && e[i].bandwidth_bps == bandwidth &&
                 !strcmp(e[i].way.iface < 0 ? "-" : t->ifaces[e[i].way.iface].name, iface);
    return found == 1;
}

static int is_ip(const mcf_learned *e, uint32_t ip)
{
    uint32_t is;
    return mcf_ip6_is_ip(&e->ip, &is) && is == ip;
}

/* The tables that people can look at, in the example network. */
static void test_tables(void)
{
    static mcf_learned e[MCF_MAX_LEARNED];
    static mcf_route_entry routes[MCF_MAX_IFACES + 1];
    mcf_probe r;
    int echo1 = device_named("test1"), s1 = device_named("s1"), r1 = device_named("r1");
    CHECK(!mcf_fabric_learned(f, echo1, e) && !mcf_fabric_learned(f, s1, e) && !mcf_fabric_learned(f, r1, e));
    CHECK(probe("test1", 0x0A00020A, 64, &r) == 0 && r.state == MCF_PROBE_REPLY);
    CHECK(mcf_fabric_learned(f, echo1, e) == 1 && is_ip(&e[0], 0x0A000101) && e[0].known &&
          !memcmp(e[0].mac, t->ifaces[mcf_topology_find(t, "r1.int1")].mac, 6));
    CHECK(mcf_fabric_learned(f, r1, e) == 2 && is_ip(&e[0], 0x0A00010A) && is_ip(&e[1], 0x0A000C02) &&
          e[1].iface == mcf_topology_find(t, "r1.int2") && e[0].age_ms >= 0 && e[0].age_ms < 2000);
    CHECK(mcf_fabric_learned(f, s1, e) == 2 && e[0].iface != e[1].iface && mcf_ip6_is_none(&e[0].ip) && e[0].known);
    mcf_fabric_forget(f, s1);
    mcf_fabric_forget(f, echo1);
    CHECK(!mcf_fabric_learned(f, s1, e) && !mcf_fabric_learned(f, echo1, e) && mcf_fabric_learned(f, r1, e) == 2);
    CHECK(probe("test1", 0x0A00020A, 64, &r) == 0 && mcf_fabric_learned(f, echo1, e) == 1); /* it asks again */
    /* While nobody answers, the entry has no MAC address, and then it goes. */
    mcf_fabric_probe(f, echo1, 0x0A000163, 64, 0, now * MS);
    CHECK(mcf_fabric_learned(f, echo1, e) == 2 && is_ip(&e[1], 0x0A000163) && !e[1].known);
    mcf_fabric_forget(f, echo1); /* with a packet waiting */
    CHECK(!mcf_fabric_learned(f, echo1, e));
    probe("test1", 0x0A000163, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && !mcf_fabric_learned(f, echo1, e));
    /* A switch forgets after five minutes. */
    CHECK(mcf_fabric_learned(f, s1, e) == 2);
    mcf_fabric_tick(f, (now += 301000) * MS);
    CHECK(!mcf_fabric_learned(f, s1, e));

    CHECK(mcf_fabric_routes(f, r1, routes) == 6 && routes[2].direct && !routes[3].direct &&
          routes[0].network == 0x0A000100 && routes[0].mask == 0xFFFFFF00);
    CHECK(has_route("r1", 0x0A000100, "int1", 0, 0, 0, 0) && has_route("r1", 0x0A000200, "int2", 0x0A000C02, 1, 0, 0));
    CHECK(mcf_fabric_routes(f, echo1, routes) == 2 && routes[0].direct && !routes[1].mask);
    CHECK(has_route("test1", 0, "int1", 0x0A000101, -1, 0, 0));
    CHECK(!mcf_fabric_routes(f, s1, routes));
}

static size_t seen_bytes;
/* Sends a ping, and puts together the pieces of what comes back. Returns their number. */
static int ping_in_pieces(uint32_t to, const uint8_t *mac, size_t payload, uint32_t bits, size_t largest)
{
    static uint8_t big[70000];
    size_t total = ip(big, CLIENT, mac, MCF_ICMP, 0x0A000180, to, 0, payload) - 34;
    int count = 0;
    received[CLIENT] = 0;
    seen_bytes = 0;
    for (size_t at = 0; at < total; at += largest) { /* a VM splits what does not fit its own MTU */
        uint8_t p[MCF_ETH_MAX + 1000];
        size_t n = total - at < largest ? total - at : largest;
        mcf_ip_header(p, mac, macs[CLIENT], MCF_ICMP, 0x0A000180, to, n);
        mcf_put16(p + 18, 77);
        mcf_put16(p + 20, bits | (uint32_t)(at / 8) | (at + n < total ? 0x2000 : 0));
        mcf_put16(p + 24, 0);
        mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, 20)));
        memcpy(p + 34, big + 34 + at, n);
        send(CLIENT, p, 34 + n);
    }
    for (int i = 0; i < all_count; i++) {
        const uint8_t *q = all[i].data;
        size_t at = (size_t)(mcf_get16(q + 20) & 0x1FFF) * 8, n = mcf_get16(q + 16) - 20u;
        if (mcf_get16(q + 12) != MCF_TYPE_IP || q[23] != MCF_ICMP)
            continue;
        CHECK(!mcf_checksum(mcf_sum(0, q + 14, 20)) && all[i].length == 34 + n);
        memcpy(whole + at, q + 34, n);
        seen_bytes += n;
        count++;
    }
    return count;
}

/* The time until a TCP port answers. */
static void test_tcp_probe(void)
{
    uint8_t p[1600];
    uint32_t given;
    mcf_probe r;
    lab(TRIANGLE("", "-iface|w|nat\n", "r1.a|r2.a\nr1.b|r3.a\nr2.b|r3.b\n"));
    int e1 = device_named("e1");
    CHECK(dhcp(CLIENT, 1, 0, 0, &given) == 2);
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A00010A));
    for (int i = 0; i < 6; i++) { /* open, closed, and answers that are not for it */
        received[CLIENT] = 0;
        mcf_fabric_probe(f, e1, 0x0A000180, 64, 443, now * MS);
        const uint8_t *syn = last[CLIENT].data;
        CHECK(received[CLIENT] == 1 && last[CLIENT].length == 58 && intact(syn, 58) && syn[23] == MCF_TCP && syn[22] == 64);
        CHECK(syn[47] == 2 && mcf_get16(syn + 36) == 443 && mcf_get32(syn + 26) == 0x0A00010A);
        uint16_t from = mcf_get16(syn + 34);
        uint32_t sequence = mcf_get32(syn + 38);
        size_t n = ip(p, CLIENT, syn + 6, MCF_TCP, 0x0A000180, 0x0A00010A, from, 20);
        mcf_put16(p + 34, i == 2 ? 444 : 443);
        mcf_put32(p + 38, 1000);
        mcf_put32(p + 42, sequence + (i == 3 ? 2 : 1));
        p[46] = 0x50;
        p[47] = i == 1 ? 0x14 : i == 4 ? 0x10 : 0x12;
        mcf_put16(p + 50, 0);
        mcf_put16(p + 50, mcf_checksum(mcf_sum(MCF_TCP + 20, p + 26, 28)) ^ (i == 5));
        now += 7;
        send(CLIENT, p, n);
        r = mcf_fabric_probe_result(f);
        CHECK(r.state == (i == 0 ? MCF_PROBE_REPLY : i == 1 ? MCF_PROBE_REFUSED : MCF_PROBE_WAITING));
        CHECK(i > 1 || (r.from == 0x0A000180 && r.time_ns == 7 * MS));
        if (i == 0) /* it gives up the connection */
            CHECK(received[CLIENT] == 2 && intact(syn, 54) && syn[47] == 4 && mcf_get32(syn + 38) == sequence + 1 &&
                  mcf_get16(syn + 34) == from);
    }
    probe_port = 22;
    CHECK(probe("e1", 0x0A000201, 64, &r) >= 0 && r.state == MCF_PROBE_REFUSED && r.from == 0x0A000201);
    /* the far side of that router, and a test host */
    CHECK(probe("e1", 0x0A001701, 64, &r) >= 0 && r.state == MCF_PROBE_REFUSED && r.from == 0x0A001701);
    CHECK(probe("r2", 0x0A00010A, 64, &r) >= 0 && r.state == MCF_PROBE_REFUSED && r.from == 0x0A00010A);
    CHECK(probe("e1", 0x0A000201, 1, &r) >= 0 && r.state == MCF_PROBE_EXPIRED && r.from == 0x0A000101);
    probe("r1", 0x0A000163, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1); /* nobody has that address */
    CHECK(probe("e1", 0x0A00010A, 64, &r) >= 0 && r.state == MCF_PROBE_REFUSED);
    internet_count = 0;
    probe("e1", 0x01010101, 64, &r);
    CHECK(internet_count == 1 && internet.data[23] == MCF_TCP && intact(internet.data, internet.length));
    probe_port = 0;
    CHECK(probe("e1", 0x0A000201, 64, &r) >= 0 && r.state == MCF_PROBE_REPLY);
}

/* A packet passes many routers, and its answer comes back, all in nested calls. */
static void test_long_way(void)
{
    enum { ROUTERS = 60 };
    static char text[32768];
    size_t n = (size_t)snprintf(text, sizeof text, "[global]\nversion=1\nmtu=9000\n[routers]\n");
#define ADD(...) n += (size_t)snprintf(text + n, sizeof text - n, __VA_ARGS__)
    for (int i = 0; i < ROUTERS; i++)
        ADD("r%d|R\n-iface|a|address=10.0.%d.2/24\n-iface|b|address=10.0.%d.1/24\n", i, i, i + 1);
    ADD("[echo-hosts]\nnear|E\n-iface|x|address=10.0.0.10/24\nfar|E\n-iface|x|address=10.0.%d.10/24\n[links]\n", ROUTERS);
    ADD("near.x|r0.a\nfar.x|r%d.b\n", ROUTERS - 1);
    for (int i = 1; i < ROUTERS; i++)
        ADD("r%d.b|r%d.a\n", i - 1, i);
#undef ADD
    mcf_probe r;
    CHECK(mcf_topology_parse(t, text));
    start();
    for (int i = 0; i < 3; i++) /* until the neighbors are known */
        probe("near", 0x0A00000Au | ROUTERS << 8, 64, &r);
    CHECK(r.state == MCF_PROBE_REPLY && r.from == (0x0A00000Au | ROUTERS << 8));
}

/* Links that take only small packets. */
static void test_mtu(void)
{
    uint8_t p[1600];
    uint32_t given;
    mcf_probe r;
    lab(TRIANGLE("mtu=1400", "", "r1.a|r2.a|mtu=1000\nr1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(dhcp(CLIENT, 1, 0, 0, &given) == 2 && given == 0x0A000180);
    const uint8_t *o = last[CLIENT].data + 42 + 240;
    unsigned told = 0;
    for (; o < last[CLIENT].data + last[CLIENT].length && *o != 255; o += 2 + o[1])
        if (*o == 26 && o[1] == 2)
            told = mcf_get16(o + 2);
    CHECK(told == 1400);
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A000101));
    const uint8_t *mac = t->ifaces[mcf_topology_find(t, "r1.lan")].mac;
    const uint32_t there = 0x0A000201;
    CHECK(probe("r1", there, 64, &r) >= 0 && r.state == MCF_PROBE_REPLY); /* now the neighbors are known */
    /* What fits is passed on whole. */
    keep_all = 1;
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 980, 0x4000, 9999) == 1 && whole[0] == 0 && seen_bytes == 980);
    /* What does not is refused if it must not be split, with the size that fits. */
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 981, 0x4000, 9999) == 1 && whole[0] == 3 && whole[1] == 4 && mcf_get16(whole + 6) == 1000);
    CHECK(mcf_get32(all[0].data + 26) == 0x0A000101 && !mcf_checksum(mcf_sum(0, whole, seen_bytes)));
    /* Otherwise it is split, also on the way back, and the answer is complete. */
    static const size_t sizes[] = {981, 1380, 4008, 20001};
    for (int i = 0; i < 4; i++) {
        all_count = 0;
        int pieces = ping_in_pieces(there, mac, sizes[i], 0, 1376);
        CHECK(pieces >= 2 && seen_bytes == sizes[i] && whole[0] == 0 && !mcf_checksum(mcf_sum(0, whole, sizes[i])));
        CHECK(whole[sizes[i] - 1] == 0x5A);
        for (int k = 0; k < all_count; k++)
            CHECK(all[k].length <= 14 + 1000);
    }
    /* A packet with a piece missing gets no answer. */
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 2000, 0x2000, 1376) == 0);
    /* On its own link, nobody tells the VM anything. */
    mcf_pipe *wire = mcf_fabric_link(f, ifaces[CLIENT]);
    uint64_t before = wire->dropped;
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 1381, 0x4000, 9999) == 0 && wire->dropped == before + 1);
    static uint8_t huge[9015];
    memcpy(huge, p, 60);
    send(CLIENT, huge, sizeof huge);
    CHECK(wire->dropped == before + 2);
    /* From the internet, it is split even if it must not be, since nobody there can be told. */
    lab(TRIANGLE("", "-iface|w|nat\n", "r1.a|r2.a\nr1.b|r3.a|mtu=1200\nr2.b|r3.b\n"));
    CHECK(dhcp(CLIENT, 1, 0, 0, &given) == 2);
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A000101));
    size_t n = ip(p, OTHER, everyone, MCF_TCP, 0x01010101, 0x0A000180, 5555, 1480);
    mcf_put16(p + 20, 0x4000);
    mcf_put16(p + 24, 0);
    mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, 20)));
    received[CLIENT] = 0;
    mcf_fabric_from_internet(f, device_named("r3"), p, n, now * MS);
    CHECK(received[CLIENT] == 2);
    /* Jumbo frames stay whole inside, but the internet takes no more than 1500 bytes. */
    lab(TRIANGLE("mtu=9000", "-iface|w|nat\n", "r1.a|r2.a\nr1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(dhcp(CLIENT, 1, 0, 0, &given) == 2);
    for (o = last[CLIENT].data + 42 + 240, told = 0; o < last[CLIENT].data + last[CLIENT].length && *o != 255; o += 2 + o[1])
        if (*o == 26 && o[1] == 2)
            told = mcf_get16(o + 2);
    CHECK(told == 9000);
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A000101));
    mac = t->ifaces[mcf_topology_find(t, "r1.lan")].mac;
    CHECK(probe("r1", there, 64, &r) >= 0 && probe("r1", 0x0A000301, 64, &r) >= 0);
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 8980, 0x4000, 9999) == 1 && whole[0] == 0 && seen_bytes == 8980);
    all_count = 0;
    CHECK(ping_in_pieces(there, mac, 20000, 0, 8976) == 3 && whole[0] == 0 && !mcf_checksum(mcf_sum(0, whole, 20000)));
    internet_count = all_count = 0;
    CHECK(ping_in_pieces(0x01010101, mac, 8980, 0x4000, 9999) == 1 && whole[0] == 3 && whole[1] == 4 &&
          mcf_get16(whole + 6) == 1500 && !internet_count);
    memset(whole, 0, sizeof whole);
    all_count = 0;
    CHECK(!ping_in_pieces(0x01010101, mac, 8980, 0, 9999) && internet_count == 7 && internet.length == 14 + 20 + 100);
    CHECK(whole[0] == 8 && whole[8979] == 0x5A && !mcf_checksum(mcf_sum(0, whole, 8980)));
    internet_count = 0;
    ping_in_pieces(0x01010101, mac, 1480, 0x4000, 9999);
    CHECK(internet_count == 1 && internet.length == 1514);
    keep_all = 0;
}

static void test_routing(const char *folder, uint8_t *end)
{
    char path[1024];
    uint8_t p[1600], *mac;
    mcf_probe r;
    size_t n;
    uint32_t given;

    /* The example: every test host reaches every other through two routers. */
    snprintf(path, sizeof path, "%s/three-routers.topology", folder);
    CHECK(mcf_topology_load(t, path));
    start();
    test_tables();
    static const char *const echo[3] = {"test1", "test2", "test3"};
    for (uint32_t a = 0; a < 3; a++)
        for (uint32_t b = 0; b < 3; b++) {
            uint32_t to = 0x0A00010A + b * 256;
            CHECK(probe(echo[a], to, 64, &r) == 0 && r.state == MCF_PROBE_REPLY && r.from == to);
            if (a != b)
                CHECK(hop(echo[a], to, 1, 0x0A000101 + a * 256) && !hop(echo[a], to, 2, to) && hop(echo[a], to, 3, to));
        }
    CHECK(hop("test1", 0x0A00020A, 2, 0x0A000C02)); /* Router 2, by its side of the link */
    CHECK(hop("test1", 0x0A001701, 64, 0x0A001701)); /* any address of a router answers */
    probe("test1", 0x0A000901, 64, &r); /* no such network */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && r.from == 0x0A000101);
    probe("test1", 0x0A000263, 64, &r); /* nobody there: Router 2 says so */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && r.from == 0x0A000C02);
    probe("test1", 0x0A000163, 64, &r); /* the same on its own network */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && r.from == 0x0A00010A);

    /* Routers can ping too, using the address of the side that leads there. */
    CHECK(probe("r1", 0x0A00030A, 64, &r) == 0 && r.state == MCF_PROBE_REPLY);
    CHECK(hop("r1", 0x0A00030A, 1, 0x0A000D02) && hop("r1", 0x0A00030A, 2, 0x0A00030A));
    CHECK(hop("r1", 0x0A000101, 64, 0x0A000101)); /* itself */
    probe("r1", 0x0A000901, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0);

    /* By hops the direct link is used, however slow; by latency, the faster way. */
#define SLOW "r1.a|r2.a|delay=50ms\nr1.b|r3.a|delay=10ms\nr2.b|r3.b|delay=10ms\n"
    lab(TRIANGLE("routing=hops", "", SLOW));
    probe("e1", 0x0A000201, 64, &r); /* the first one also waits for ARP */
    CHECK(probe("e1", 0x0A000201, 64, &r) == 100000 && hop("e1", 0x0A000201, 2, 0x0A000201));
    lab(TRIANGLE("routing=latency", "", SLOW));
    probe("e1", 0x0A000201, 64, &r);
    CHECK(probe("e1", 0x0A000201, 64, &r) == 40000);
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000D02) && hop("e1", 0x0A000201, 3, 0x0A000201));
    CHECK(has_route("r1", 0x0A000200, "b", 0x0A000D02, 2, 20000, 0));
    /* Changing a running link changes how long it takes, but not the way. */
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "r1.b"))->settings, "delay=500ms"));
    CHECK(probe("e1", 0x0A000201, 64, &r) == 530000 && hop("e1", 0x0A000201, 2, 0x0A000D02));
    /* With equal delays, the fewest routers win. */
    lab(TRIANGLE("routing=latency", "", "r1.a|r2.a|delay=20ms\nr1.b|r3.a|delay=10ms\nr2.b|r3.b|delay=10ms\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000201));
    /* By throughput, the narrowest link on the way counts, and not the delay. */
    lab(TRIANGLE("routing=throughput", "", "r1.a|r2.a|bandwidth=10mbps\nr1.b|r3.a|delay=50ms|bandwidth=50mbps\nr2.b|r3.b\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000D02) && hop("e1", 0x0A000201, 3, 0x0A000201));
    lab(TRIANGLE("routing=throughput", "", "r1.a|r2.a|bandwidth=10mbps\nr1.b|r3.a|bandwidth=5mbps\nr2.b|r3.b\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000201));
    /* Between equals, and without any limits, the fewest routers win. */
    lab(TRIANGLE("routing=throughput", "", "r1.a|r2.a|bandwidth=10mbps\nr1.b|r3.a|bandwidth=10mbps\nr2.b|r3.b\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000201));
    lab(TRIANGLE("routing=throughput", "", "r1.a|r2.a|delay=50ms\nr1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000201));
    /* Without the link between them, the third router is used. */
    lab(TRIANGLE("routing=hops", "", "r1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(hop("e1", 0x0A000201, 2, 0x0A000D02) && hop("e1", 0x0A000201, 3, 0x0A000201));
    CHECK(hop("e1", 0x0A000C02, 1, 0x0A000101)); /* a network that nothing is linked to */
    probe("e1", 0x0A000C02, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE);

    /* The internet is behind Router 3. */
    lab(TRIANGLE("", "-iface|w|nat\n", "r1.a|r2.a\nr1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(dhcp(CLIENT, 1, 0, 0, &given) == 2 && given == 0x0A000180);
    CHECK(has_route("r1", 0, "b", 0x0A000D02, 1, 0, 0) && has_route("r3", 0, "-", 0, 0, 0, 0));
    int dns = 0; /* and Router 1 offers DNS */
    for (size_t i = 42 + 240; i + 1 < last[CLIENT].length && last[CLIENT].data[i] != 255; i += 2u + last[CLIENT].data[i + 1])
        dns |= last[CLIENT].data[i] == 6 && mcf_get32(last[CLIENT].data + i + 2) == 0x0A000101;
    CHECK(dns);
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A000101));
    mac = t->ifaces[mcf_topology_find(t, "r1.lan")].mac;
    clear();
    send(CLIENT, p, ip(p, CLIENT, mac, MCF_TCP, 0x0A000180, 0x01010101, 443, 40));
    CHECK(internet_count == 1 && internet.iface == t->ifaces[mcf_topology_find(t, "r3.w")].device &&
          internet.data[22] == 62 && intact(internet.data, internet.length));
    n = ip(p, OTHER, everyone, MCF_TCP, 0x01010101, 0x0A000180, 5555, 40);
    mcf_fabric_from_internet(f, internet.iface, p, n, now * MS);
    CHECK(received[CLIENT] == 1 && last[CLIENT].data[22] == 62 && mcf_get32(last[CLIENT].data + 26) == 0x01010101);
    send(CLIENT, p, ip(p, CLIENT, mac, MCF_UDP, 0x0A000180, 0x0A000101, 53, 41));
    CHECK(internet_count == 2 && mcf_get32(internet.data + 30) == DNS);
    n = ip(p, OTHER, everyone, MCF_UDP, DNS, 0x0A000180, 5555, 41);
    mcf_fabric_from_internet(f, internet.iface, p, n, now * MS);
    CHECK(received[CLIENT] == 2 && mcf_get32(last[CLIENT].data + 26) == 0x0A000101 &&
          intact(last[CLIENT].data, last[CLIENT].length));
    send(CLIENT, p, ip(p, CLIENT, mac, MCF_TCP, 0x0A000180, 0xC0A80001, 443, 40));
    CHECK(internet_count == 2 && last[CLIENT].data[34] == 3 && last[CLIENT].data[35] == 13);

    /* A router pings the internet, through another or by itself. */
    static const char *const askers[2] = {"r1", "r3"};
    for (int i = 0; i < 2; i++) {
        int device = 0;
        while (strcmp(t->devices[device].name, askers[i]) != 0)
            device++;
        clear();
        mcf_fabric_probe(f, device, 0x01010101, 64, 0, now * MS);
        CHECK(internet_count == 1 && internet.data[34] == 8);
        n = internet.length;
        memcpy(p, internet.data, n);
        mcf_put16(p + 34, 0);
        mcf_put16(p + 36, 0);
        mcf_put16(p + 36, mcf_checksum(mcf_sum(0, p + 34, n - 34)));
        mcf_ip_header(p, everyone, everyone, MCF_ICMP, 0x01010101, mcf_get32(internet.data + 26), n - 34);
        mcf_fabric_from_internet(f, internet.iface, p, n, now * MS);
        CHECK(mcf_fabric_probe_result(f).state == MCF_PROBE_REPLY && mcf_fabric_probe_result(f).from == 0x01010101);
    }

    /* A VM uses a test host: ping, and traceroute with UDP or TCP. */
    mac = t->ifaces[mcf_topology_find(t, "e1")].mac;
    clear();
    send(CLIENT, p, arp(p, CLIENT, 1, 0x0A000180, 0x0A00010A));
    CHECK(received[CLIENT] == 1 && !memcmp(last[CLIENT].data + 22, mac, 6));
    send(CLIENT, p, n = ip(p, CLIENT, mac, MCF_ICMP, 0x0A000180, 0x0A00010A, 0, 64));
    CHECK(received[CLIENT] == 2 && last[CLIENT].data[34] == 0 && last[CLIENT].data[22] == 64 &&
          !memcmp(last[CLIENT].data + 42, p + 42, 56) && intact(last[CLIENT].data, n));
    for (int i = 0; i < 2; i++) {
        n = ip(p, CLIENT, mac, i ? MCF_TCP : MCF_UDP, 0x0A000180, 0x0A00010A, i ? 80 : 33434, 40);
        p[22] = 1; /* the last hop */
        mcf_put16(p + 24, 0);
        mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, 20)));
        send(CLIENT, p, n);
        CHECK(received[CLIENT] == 3 + i && last[CLIENT].data[34] == 3 && last[CLIENT].data[35] == 3 &&
              mcf_get32(last[CLIENT].data + 26) == 0x0A00010A);
    }
    /* It is not a router, and does not answer broadcasts. */
    send(CLIENT, p, ip(p, CLIENT, mac, MCF_ICMP, 0x0A000180, 0x0A000201, 0, 64));
    send(CLIENT, p, ip(p, CLIENT, mac, MCF_ICMP, 0x0A000180, 0x0A0001FF, 0, 64));
    CHECK(received[CLIENT] == 4);

    /* Damaged packets, also to the test host and while it waits for an answer. */
    memcpy(gateway[0], mac, 6);
    memcpy(gateway[1], mac, 6);
    for (int i = 0; end && i < 200000; i++) {
        if (i % 50 == 0)
            mcf_fabric_probe(f, i % 100 ? t->ifaces[mcf_topology_find(t, "e1")].device : 0, 0x0A000180, 64, 0, now * MS);
        n = ip(p, CLIENT, mac, MCF_ICMP, 0x0A000180, 0x0A00010A, 0, 8 + (size_t)rand() % 60);
        static const uint8_t types[] = {0, 3, 8, 11};
        p[34] = types[rand() % 4];
        p[42] = (uint8_t)(rand() % 3 ? 0x45 + rand() % 3 : rand());
        p[51 < n ? 51 : 42] = 1;
        for (int k = rand() % 3; k > 0; k--)
            p[34 + (size_t)rand() % (n - 34)] = (uint8_t)rand();
        mcf_put16(p + 36, 0);
        mcf_put16(p + 36, mcf_checksum(mcf_sum(0, p + 34, n - 34)));
        memcpy(end - n, p, n);
        send(CLIENT, end - n, n);
    }
    hostile(end);
}

/* In random networks, following the routes always arrives, by a way as good as
 * the best one, which is found here by trying every router in between. */
static void test_random_routes(void)
{
    enum { MOST = 9 };
    static const char *const bandwidths[] = {"unlimited", "10mbps", "20mbps", "50mbps"};
    static char text[16384];
    unsigned seed = 1;
#define RANDOM(n) ((int)((seed = seed * 1103515245u + 12345u) >> 16 & 0x7FFF) % (n))
    for (int round = 0; round < 600; round++) {
        int n = 2 + RANDOM(MOST - 1), links = RANDOM(2 * n + 1), a[2 * MOST], b[2 * MOST];
        size_t size = 0;
#define ADD(...) size += (size_t)snprintf(text + size, sizeof text - size, __VA_ARGS__)
        for (int k = 0; k < links; k++) {
            a[k] = RANDOM(n);
            b[k] = (a[k] + 1 + RANDOM(n - 1)) % n;
        }
        ADD("[global]\nversion=1\nrouting=%s\n[routers]\n", mcf_routing_names[round % MCF_MANUAL]);
        for (int i = 0; i < n; i++) {
            ADD("r%d|R\n-iface|lan|address=10.1.%d.1/24\n", i, i);
            for (int k = 0; k < links; k++)
                if (a[k] == i || b[k] == i)
                    ADD("-iface|p%d|address=10.2.%d.%d/30\n", k, k, a[k] == i ? 1 : 2);
        }
        ADD("[echo-hosts]\n");
        for (int i = 0; i < n; i++)
            ADD("e%d|E\n-iface|int1|address=10.1.%d.10/24\n", i, i);
        ADD("[links]\n");
        for (int i = 0; i < n; i++)
            ADD("r%d.lan|e%d.int1\n", i, i);
        for (int k = 0; k < links; k++)
            ADD("r%d.p%d|r%d.p%d|delay=%dms|bandwidth=%s\n", a[k], k, b[k], k, RANDOM(4) * 5, bandwidths[RANDOM(4)]);
#undef ADD
        int ok = mcf_topology_parse(t, text);
        CHECK(ok);
        if (!ok) {
            fprintf(stderr, "%s\n", t->error);
            return;
        }
        uint64_t hops[MOST][MOST], delay[MOST][MOST], width[MOST][MOST];
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) {
                hops[i][j] = delay[i][j] = i == j ? 0 : UINT32_MAX;
                width[i][j] = i == j ? UINT64_MAX : 0;
            }
        uint8_t cuts[MCF_MAX_LINKS] = {0}; /* every second network has some failures */
        for (int k = 0; k < links && round % 2; k++)
            cuts[n + k] = RANDOM(4) == 0;
#define BEST(x, y, less) do { uint64_t new_ = (y); if (less) (x) = new_; } while (0)
        for (int k = 0; k < links; k++) {
            const mcf_link_settings *s = &t->links[n + k].settings;
            if (cuts[n + k])
                continue;
            for (int way = 0; way < 2; way++) {
                int i = way ? a[k] : b[k], j = way ? b[k] : a[k];
                hops[i][j] = 1;
                BEST(delay[i][j], s->delay_us, new_ < delay[i][j]);
                BEST(width[i][j], s->bandwidth_bps ? s->bandwidth_bps : UINT64_MAX, new_ > width[i][j]);
            }
        }
        for (int k = 0; k < n; k++)
            for (int i = 0; i < n; i++)
                for (int j = 0; j < n; j++) {
                    BEST(hops[i][j], hops[i][k] + hops[k][j], new_ < hops[i][j]);
                    BEST(delay[i][j], delay[i][k] + delay[k][j], new_ < delay[i][j]);
                    BEST(width[i][j], width[i][k] < width[k][j] ? width[i][k] : width[k][j], new_ > width[i][j]);
                }
#undef BEST
        mcf_routing *routes = mcf_routing_new(t, cuts, NULL);
        CHECK(routes);
        for (int i = 0; routes && i < n; i++)
            for (int j = 0; j < n; j++) {
                uint32_t ip = 0x0A01000A + (uint32_t)j * 256;
                uint64_t took = 0, waited = 0, narrowest = UINT64_MAX;
                int at = i; /* routers are the first devices */
                mcf_route way = mcf_routing_find(routes, at, ip);
                while (way.iface >= 0 && way.via != ip && took <= MOST) {
                    const mcf_link_settings *s = &t->links[t->ifaces[way.iface].link].settings;
                    int peer = mcf_topology_peer(t, way.iface);
                    CHECK(t->ifaces[way.iface].device == at && t->ifaces[peer].address == way.via);
                    took++;
                    waited += s->delay_us;
                    if (s->bandwidth_bps && s->bandwidth_bps < narrowest)
                        narrowest = s->bandwidth_bps;
                    at = t->ifaces[peer].device;
                    way = mcf_routing_find(routes, at, ip);
                }
                if (!width[i][j]) {
                    CHECK(way.iface < 0 && !took);
                    continue;
                }
                CHECK(way.via == ip && at == j && took < (uint64_t)n);
                CHECK(t->routing == MCF_BY_HOPS ? took == hops[i][j] :
                      t->routing == MCF_BY_LATENCY ? waited == delay[i][j] : narrowest == width[i][j]);
            }
        for (int d = 0; routes && d < 2 * n; d++) { /* the routing table says the same */
            static mcf_route_entry e[MCF_MAX_IFACES + 1];
            int count = mcf_routing_list(routes, d, e), reached = 0;
            for (int k = 0; k < count; k++) {
                uint32_t ip = e[k].mask ? e[k].network + 3 : 0x01010101;
                mcf_route way = mcf_routing_find(routes, d, ip);
                CHECK(way.iface == e[k].way.iface && way.via == (e[k].direct ? ip : e[k].way.via));
                int j = (int)(e[k].network >> 8 & 255);
                if (d >= n || e[k].network >> 16 != 0x0A01)
                    continue;
                reached++;
                CHECK(e[k].direct ? j == d : t->routing == MCF_BY_HOPS ? (uint64_t)e[k].hops == hops[d][j] :
                      t->routing == MCF_BY_LATENCY ? e[k].delay_us == delay[d][j] :
                      e[k].bandwidth_bps == (width[d][j] == UINT64_MAX ? 0 : width[d][j]));
            }
            for (int j = 0; d < n && j < n; j++)
                reached -= width[d][j] != 0;
            CHECK(!reached);
        }
        mcf_routing_free(routes);

        /* The same routes set by hand lead everywhere too, and are listed. */
        static mcf_manual_routes hand;
        static mcf_topology by_hand;
        by_hand = *t;
        by_hand.routing = MCF_MANUAL;
        CHECK(mcf_routing_fill(&by_hand, &hand));
        routes = mcf_routing_new(&by_hand, NULL, &hand);
        int listed = 0;
        for (int i = 0; routes && i < n; i++) {
            static mcf_route_entry e[MCF_ROUTE_ROWS];
            for (int k = mcf_routing_list(routes, i, e) - 1; k >= 0; k--)
                listed += e[k].manual && !e[k].unusable && !e[k].direct;
            for (int j = 0; j < n; j++) {
                uint32_t ip = 0x0A01000A + (uint32_t)j * 256;
                int at = i, steps = 0;
                mcf_route way = mcf_routing_find(routes, at, ip);
                for (; way.iface >= 0 && way.via != ip && steps <= MOST; steps++) {
                    at = t->ifaces[mcf_topology_peer(t, way.iface)].device;
                    way = mcf_routing_find(routes, at, ip);
                }
                CHECK(way.iface >= 0 ? at == j && steps < n : round % 2 || !width[i][j]);
            }
        }
        CHECK(listed == hand.count);
        mcf_routing_free(routes);
    }
#undef RANDOM
}

static int64_t seen; /* round trip of the last ping, or -1 */
static int reaches(const char *from, uint32_t to)
{
    mcf_probe r;
    seen = probe(from, to, 64, &r);
    return r.state == MCF_PROBE_REPLY;
}

static void cut(const char *iface, int down)
{
    const mcf_link *l = &t->links[t->ifaces[mcf_topology_find(t, iface)].link];
    mcf_fabric_link(f, l->a)->down = mcf_fabric_link(f, l->b)->down = down;
    mcf_fabric_cut(f, now * MS);
}

/* When something fails, routers find another way after a while. */
static void test_failures(void)
{
    enum { E1 = 0x0A00010A, R2 = 0x0A000201 };
    mcf_probe r;
    int64_t when;
    lab(TRIANGLE("reroute=5s", "-iface|w|nat\n", "r1.a|r2.a\nr1.b|r3.a\nr2.b|r3.b\n"));
    CHECK(hop("e1", R2, 2, R2) && mcf_fabric_rerouted(f, &when) == 0);
    const int64_t before = now;
    cut("r1.a", 1);
    CHECK(mcf_fabric_next(f) == (now + 5000) * MS);
    probe("e1", R2, 64, &r); /* nobody has noticed yet */
    CHECK(r.state == MCF_PROBE_WAITING || r.state == MCF_PROBE_UNREACHABLE);
    CHECK(now > before + 5000 && mcf_fabric_rerouted(f, &when) == 1 && when == (before + 5000) * MS);
    CHECK(hop("e1", R2, 2, 0x0A000D02) && hop("e1", R2, 3, R2)); /* through Router 3 */
    CHECK(has_route("r1", 0x0A000200, "b", 0x0A000D02, 2, 0, 0) && !reaches("e1", 0x0A000C02)); /* that network is gone */
    probe("e1", 0x0A000C02, 64, &r); /* and is not looked for in the internet */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && !internet_count);
    cut("r1.a", 0);
    CHECK(hop("e1", R2, 2, 0x0A000D02)); /* a repair takes as long */
    mcf_fabric_run(f, (now += 5000) * MS);
    CHECK(hop("e1", R2, 2, R2) && reaches("e1", 0x0A000C02) && mcf_fabric_rerouted(f, &when) == 2);

    /* Two failures, one after the other, are each noticed in time. */
    cut("r1.a", 1);
    mcf_fabric_run(f, (now += 4000) * MS);
    cut("r1.b", 1);
    mcf_fabric_run(f, (now += 1000) * MS);
    CHECK(mcf_fabric_rerouted(f, &when) == 3 && mcf_fabric_next(f) == (now + 4000) * MS);
    mcf_fabric_run(f, (now += 4000) * MS);
    CHECK(mcf_fabric_rerouted(f, &when) == 4 && mcf_fabric_next(f) == INT64_MAX);
    probe("e1", R2, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && r.from == 0x0A000101);
    cut("r1.b", 1); /* nothing new */
    CHECK(mcf_fabric_next(f) == INT64_MAX);

    /* Of several changes, each is noticed at its own time, and not with an earlier one. */
    cut("r1.b", 0);
    mcf_fabric_run(f, (now += 1000) * MS);
    cut("r1.a", 0);
    mcf_fabric_run(f, (now += 1000) * MS);
    cut("r1.b", 1);
    mcf_fabric_run(f, (now += 3000) * MS);
    CHECK(mcf_fabric_rerouted(f, &when) == 5 && when == now * MS && mcf_fabric_next(f) == (now + 1000) * MS);
    CHECK(has_route("r1", 0x0A000200, "b", 0x0A000D02, 2, 0, 0)); /* although r1.b is cut again and r1.a works */
    mcf_fabric_run(f, (now += 1000) * MS);
    CHECK(mcf_fabric_rerouted(f, &when) == 6 && has_route("r1", 0x0A000200, "a", 0x0A000C02, 1, 0, 0));
    CHECK(has_route("r1", 0x0A000300, "b", 0x0A000D02, 1, 0, 0)); /* it does not know about the last one yet */
    mcf_fabric_run(f, (now += 1000) * MS);
    CHECK(mcf_fabric_rerouted(f, &when) == 7 && has_route("r1", 0x0A000300, "a", 0x0A000C02, 2, 0, 0));
    CHECK(mcf_fabric_next(f) == INT64_MAX);
    CHECK(mcf_fabric_next(f) == INT64_MAX);

    /* A router that is off: others go around it, and it forgets its neighbors. */
    lab(TRIANGLE("reroute=0ms", "", "r1.a|r2.a|delay=5ms\nr1.b|r3.a\nr2.b|r3.b|delay=1ms\n"));
    static mcf_learned learned[MCF_MAX_LEARNED];
    const int r3 = device_named("r3");
    CHECK(reaches("e1", 0x0A000301) && mcf_fabric_learned(f, r3, learned) > 0);
    mcf_fabric_power(f, r3, 0, now * MS);
    mcf_fabric_run(f, now * MS);
    CHECK(!mcf_fabric_is_on(f, r3) && !mcf_fabric_learned(f, r3, learned));
    CHECK(!reaches("e1", 0x0A000301) && reaches("e1", R2));
    cut("r1.b", 1); /* cut and off at the same time: both must end */
    mcf_fabric_power(f, r3, 1, now * MS);
    mcf_fabric_run(f, now * MS);
    CHECK(mcf_fabric_is_on(f, r3) && !hop("e1", 0x0A000301, 2, 0x0A000301) && hop("e1", 0x0A000301, 3, 0x0A000301));
    const int s1 = device_named("s1"); /* a switch */
    mcf_fabric_power(f, s1, 0, now * MS);
    mcf_fabric_run(f, now * MS);
    CHECK(!reaches("e1", 0x0A000101) && !reaches("r2", E1) && !mcf_fabric_learned(f, s1, learned));
    mcf_fabric_power(f, s1, 1, now * MS);
    mcf_fabric_run(f, now * MS);
    CHECK(reaches("e1", R2) && reaches("r2", E1));

    /* Never. */
    lab(TRIANGLE("reroute=off", "", "r1.a|r2.a\nr1.b|r3.a\nr2.b|r3.b\n"));
    cut("r1.a", 1);
    CHECK(mcf_fabric_next(f) == INT64_MAX);
    mcf_fabric_run(f, (now += 60000) * MS);
    CHECK(!reaches("e1", R2) && !mcf_fabric_rerouted(f, &when));

    /* Routers that share a network through a switch: one is cut off from it, but gets there through the other. */
    lab("[global]\nversion=1\nreroute=0ms\n[routers]\n"
        "r1|R\n-iface|lan|address=10.0.1.1/24\n-iface|a|address=10.0.12.1/30\n"
        "r2|R\n-iface|lan|address=10.0.1.2/24\n-iface|a|address=10.0.12.2/30\n"
        "[switches]\ns1|S\n-iface|intX\n[test-hosts]\ne1|E\n-iface|int1|address=10.0.1.10/24|gateway=10.0.1.2\n"
        "[hosts]\nclient|C\n-iface|int1\nserver|S\n-iface|int1\nother|O\n-iface|int1\n"
        "[links]\nr1.lan|s1.intX\nr2.lan|s1.intX\ne1.int1|s1.intX\nr1.a|r2.a\n");
    CHECK(hop("r1", E1, 1, E1));
    cut("r1.lan", 1);
    mcf_fabric_run(f, now * MS);
    CHECK(hop("r1", E1, 1, 0x0A000C02) && hop("r1", E1, 2, E1));

    /* A region of a cloud, and then the whole cloud. */
    lab("[global]\nversion=1\n[clouds]\ncloud|C\n-region|east|address=10.1.0.1/24\n-region|west|address=10.2.0.1/24\n"
        "[test-hosts]\ne1|E\n-iface|int1|address=10.1.0.5/24\ne2|E\n-iface|int1|address=10.1.0.6/24\n"
        "w1|W\n-iface|int1|address=10.2.0.5/24\n"
        "[hosts]\nclient|C\n-iface|int1\nserver|S\n-iface|int1\nother|O\n-iface|int1\n"
        "[links]\ne1.int1|east.intX\ne2.int1|east.intX\nw1.int1|west.intX\n");
    CHECK(reaches("e1", 0x0A020005) && reaches("e1", 0x0A010006));
    mcf_fabric_power(f, device_named("east"), 0, now * MS);
    CHECK(!reaches("e1", 0x0A020005) && !reaches("e1", 0x0A010006) && !reaches("w1", 0x0A010005) && reaches("w1", 0x0A020001));
    mcf_fabric_power(f, device_named("east"), 1, now * MS);
    mcf_fabric_power(f, device_named("cloud"), 0, now * MS);
    CHECK(!mcf_fabric_is_on(f, device_named("east")) && !reaches("e1", 0x0A010006));
    mcf_fabric_power(f, device_named("cloud"), 1, now * MS);
    CHECK(reaches("e1", 0x0A020005) && reaches("e1", 0x0A010006));
}

/* Routes that somebody sets, with all the mistakes that can be made. */
static const char *set(const char *router, const char *to, const char *via)
{
    char a[24], b[24], *field[2] = {a, b};
    mcf_manual_route r;
    snprintf(a, sizeof a, "%s", to);
    snprintf(b, sizeof b, "%s", via);
    const char *wrong = mcf_route_read(t, &r, device_named(router), field, 2);
    return wrong ? wrong : mcf_fabric_add_route(f, &r);
}

static void test_manual(const char *folder)
{
    enum { E1 = 0x0A00010A, E2 = 0x0A00020A, E3 = 0x0A00030A };
    char path[1024];
    mcf_probe r;
    static mcf_route_entry e[MCF_ROUTE_ROWS];
    int64_t when;
    snprintf(path, sizeof path, "%s/missing-route.topology", folder);
    CHECK(mcf_topology_load(t, path));
    start();
    const int r1 = device_named("r1"), r3 = device_named("r3");
    CHECK(reaches("test1", E2) && reaches("test2", E3));
    CHECK(hop("test1", E3, 1, 0x0A000101) && hop("test1", E3, 2, 0x0A000C02)); /* Router 3 cannot answer */
    probe("test1", E3, 64, &r);
    CHECK(r.state == MCF_PROBE_WAITING);
    probe("test3", E1, 64, &r); /* the other way, the router says so itself */
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 0 && r.from == 0x0A000301);
    CHECK(mcf_fabric_manual(f)->count == 7 && !set("r3", "10.0.1.0/24", "10.0.23.1") && mcf_fabric_manual(f)->count == 8);
    CHECK(reaches("test1", E3) && reaches("test3", E1) && hop("test1", E3, 3, 0x0A001702));
    CHECK(mcf_fabric_routes(f, r3, e) == 5 && e[0].direct && e[1].direct && e[2].manual && e[2].network == 0x0A000100 &&
          e[2].way.via == 0x0A001701 && e[2].hops == -1 && !e[2].unusable);

    /* The smallest network counts, and a route can be replaced. A wrong one leads in a circle. */
    CHECK(set("r1", "10.0.3.10/32", "10.0.12.1") && !set("r2", "10.0.3.10/32", "10.0.12.1"));
    CHECK(reaches("test1", 0x0A000301) && mcf_fabric_manual(f)->count == 9);
    probe("test1", E3, 64, &r);
    CHECK(r.state == MCF_PROBE_EXPIRED);
    CHECK(!set("r2", "10.0.3.10/32", "10.0.23.2") && mcf_fabric_manual(f)->count == 9 && reaches("test1", E3));
    CHECK(!mcf_fabric_remove_route(f, &(mcf_manual_route){.device = device_named("r2"), .network = E3, .mask = 0xFFFFFFFFu}) && mcf_fabric_manual(f)->count == 8);
    CHECK(mcf_fabric_remove_route(f, &(mcf_manual_route){.device = device_named("r2"), .network = E3, .mask = 0xFFFFFFFFu}) && reaches("test1", E3));

    /* A default route, also for what is not in the lab at all; there, nobody knows more. */
    CHECK(!mcf_fabric_remove_route(f, &(mcf_manual_route){.device = r1, .network = 0x0A000300, .mask = 0xFFFFFF00u}) && !reaches("test1", E3));
    CHECK(!set("r1", "default", "10.0.12.2") && reaches("test1", E3));
    probe("test1", 0x08080808, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.from == 0x0A000C02 && !internet_count);
    CHECK(!set("r2", "default", "10.0.2.99")); /* nobody is there */
    probe("test1", 0x08080808, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && r.code == 1 && r.from == 0x0A000C02);
    CHECK(!set("r2", "10.99.0.0/16", "10.0.2.10")); /* a machine that does not pass on packets */
    probe("test1", 0x0A630001, 64, &r);
    CHECK(r.state == MCF_PROBE_WAITING);

    /* A router does not use a route through an interface of its own that is cut off, so a wider
     * one counts. Others do not find out. */
    CHECK(!set("r2", "10.0.0.0/8", "10.0.12.1") && !mcf_fabric_rerouted(f, &when));
    cut("r2.int3", 1);
    mcf_fabric_run(f, (now += 1000) * MS);
    int count = mcf_fabric_routes(f, device_named("r2"), e), unusable = 0;
    for (int i = 0; i < count; i++)
        unusable += e[i].unusable && e[i].network == 0x0A000300;
    CHECK(unusable == 1 && !mcf_fabric_rerouted(f, &when) && hop("test2", E3, 2, 0x0A000C01));
    CHECK(hop("test1", E3, 2, 0x0A000C02) && !reaches("test1", E3));
    cut("r2.int3", 0);
    mcf_fabric_run(f, (now += 1000) * MS);
    CHECK(reaches("test1", E3));

    /* The internet: the router that has it uses it for all that it knows nothing else about. */
#define ROW(more) TRIANGLE("routing=manual", "-iface|w|nat\n" more, "r1.a|r2.a\nr2.b|r3.b\n")
    static char text[4096];
    snprintf(text, sizeof text, "%s", ROW("-route|10.0.1.0/24|10.0.23.1\n"));
    lab(text);
    internet_count = 0;
    probe("e1", 0x01020304, 1, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE || r.state == MCF_PROBE_EXPIRED);
    probe("e1", 0x01020304, 64, &r);
    CHECK(r.state == MCF_PROBE_UNREACHABLE && !internet_count);
    CHECK(!set("r1", "default", "10.0.12.2") && !set("r2", "default", "10.0.23.2") && !set("r2", "10.0.1.0/24", "10.0.12.1"));
    probe("e1", 0x01020304, 64, &r);
    CHECK(internet_count == 1);
    probe("e1", 0x0A000909, 64, &r); /* a private address is not looked for there */
    CHECK(internet_count == 1 && r.state == MCF_PROBE_UNREACHABLE && r.from == 0x0A001702 && r.code == 13);
    probe("e1", 0x0A000201, 64, &r);
    CHECK(r.state == MCF_PROBE_REPLY);
    probe("r3", 0x01020304, 64, &r);
    CHECK(internet_count == 2);
    probe("r3", 0x0A000C01, 64, &r); /* a network of the lab without a route there */
    CHECK(internet_count == 2 && r.state == MCF_PROBE_UNREACHABLE);
    CHECK(mcf_fabric_routes(f, device_named("r3"), e) == 4 && e[2].manual && !e[3].mask && !e[3].manual && e[3].way.iface < 0);
    CHECK(!set("r3", "default", "10.0.23.1")); /* in a circle, and names are not looked up for ever */
    probe("e1", 0x01020304, 64, &r);
    CHECK(internet_count == 2 && r.state == MCF_PROBE_EXPIRED);
#undef ROW
}

/* An address on a host's network for this computer to use: the highest that nobody has. */
static void test_neighborhood(void)
{
    uint8_t p[100];
    uint32_t address, mask, spare = 0;
    start();
    CHECK(!mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare));
    send(SERVER, p, arp(p, SERVER, 1, 0xC0A8000A, 0xC0A80001));
    CHECK(mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare));
    CHECK(address == 0xC0A8000A && mask == 0xFFFFFF00 && spare == 0xC0A800FE);
    /* It stays the same until somebody else is seen there. */
    send(OTHER, p, arp(p, OTHER, 1, 0xC0A800FE, 0xC0A80001));
    CHECK(mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare) && spare == 0xC0A800FD);
    mcf_fabric_unplugged(f, ifaces[OTHER]);
    CHECK(mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare) && spare == 0xC0A800FD);
    /* A packet that it passes on for another machine does not change its address. */
    send(SERVER, p, ip(p, SERVER, gateway[0], MCF_UDP, 0x0A090909, 0xC0A80001, 9, 8));
    CHECK(mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare) && address == 0xC0A8000A);
    /* An address from another network: its size is not known. */
    send(SERVER, p, arp(p, SERVER, 1, 0x0A010105, 0x0A010101));
    CHECK(mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare));
    CHECK(address == 0x0A010105 && mask == 0xFFFFFF00 && spare == 0x0A0101FE);
    mcf_fabric_unplugged(f, ifaces[SERVER]);
    CHECK(!mcf_fabric_neighborhood(f, ifaces[SERVER], &address, &mask, &spare));
}

int main(int argc, char **argv)
{
    char path[1024];
    uint8_t p[1600];
    uint32_t address;
    size_t n;
    t = malloc(sizeof *t);
    if (argc < 2 || !t)
        return 2;
    test_random_routes();
    snprintf(path, sizeof path, "%s/small-network.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    ifaces[CLIENT] = mcf_topology_find(t, "client");
    ifaces[SERVER] = mcf_topology_find(t, "server");
    ifaces[OTHER] = mcf_topology_find(t, "other");
    memcpy(gateway[0], t->ifaces[mcf_topology_find(t, "r1.int2")].mac, 6);
    memcpy(gateway[1], t->ifaces[mcf_topology_find(t, "r1.int3")].mac, 6);
    test_neighborhood();
    start();

    /* DHCP: each LAN has its own range, and the reservation is honored. */
    CHECK(dhcp(CLIENT, 1, 0, 0, &address) == 2 && address == 0xC0A80164);
    CHECK(dhcp(CLIENT, 3, address, 0xC0A80101, &address) == 5 && address == 0xC0A80164);
    clear();
    CHECK(dhcp(SERVER, 1, 0xC0A80064, 0, &address) == 2 && address == 0xC0A8000A);
    CHECK(dhcp(SERVER, 3, 0xC0A80064, 0xC0A80001, NULL) == 6); /* not the reserved one */
    CHECK(dhcp(SERVER, 3, 0xC0A8000A, 0xC0A80001, NULL) == 5);
    CHECK(received[OTHER] > 0 && !received[CLIENT]); /* broadcasts stay on one LAN */
    CHECK(dhcp(OTHER, 1, 0, 0, &address) == 2 && address == 0xC0A80064);
    CHECK(dhcp(OTHER, 3, 0xC0A8000A, 0, NULL) == 6);
    CHECK(dhcp(OTHER, 3, 0xC0A80005, 0, NULL) == 6); /* outside the range */
    CHECK(dhcp(OTHER, 3, 0xC0A80070, 0, &address) == 5 && address == 0xC0A80070);
    CHECK(dhcp(CLIENT, 1, 0, 0, &address) == 2 && address == 0xC0A80164); /* same again */
    CHECK(dhcp(OTHER, 3, address, 0x01020304, NULL) == 0); /* chose another server */
    now += 3601 * 1000;
    CHECK(dhcp(OTHER, 1, 0, 0, &address) == 2 && address == 0xC0A80064); /* it expired */

    /* An address that somebody set by hand is not given out. */
    start();
    send(SERVER, p, arp(p, SERVER, 1, 0xC0A80064, 0xC0A80001));
    CHECK(received[SERVER] == 1 && mcf_get16(last[SERVER].data + 20) == 2 &&
          !memcmp(last[SERVER].data + 22, gateway[0], 6));
    CHECK(dhcp(OTHER, 1, 0, 0, &address) == 2 && address == 0xC0A80065);

    /* Routed traffic: the router asks for the server's MAC, then delivers. */
    start();
    n = ip(p, CLIENT, gateway[1], MCF_TCP, 0xC0A80164, 0xC0A8000A, 80, 1480);
    send(CLIENT, p, n);
    CHECK(received[SERVER] == 1 && mcf_get16(last[SERVER].data + 12) == MCF_TYPE_ARP &&
          mcf_get32(last[SERVER].data + 38) == 0xC0A8000A);
    send(SERVER, p, arp(p, SERVER, 2, 0xC0A8000A, 0xC0A80001));
    CHECK(received[SERVER] == 2 && last[SERVER].length == 1514 && last[SERVER].data[22] == 63 &&
          intact(last[SERVER].data, 1514) && mcf_get32(last[SERVER].data + 26) == 0xC0A80164 &&
          !memcmp(last[SERVER].data, macs[SERVER], 6));
    CHECK(!internet_count);

    /* GRE and any other protocol pass too. */
    send(CLIENT, p, ip(p, CLIENT, gateway[1], 47, 0xC0A80164, 0xC0A8000A, 0, 100));
    CHECK(received[SERVER] == 3 && last[SERVER].data[23] == 47);

    /* Nobody at that address: "host unreachable" after three tries. */
    send(CLIENT, p, arp(p, CLIENT, 1, 0xC0A80164, 0xC0A80101));
    clear();
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_ICMP, 0xC0A80164, 0xC0A80063, 0, 64));
    for (int i = 0; i < 4; i++)
        mcf_fabric_tick(f, (now += 1001) * MS);
    CHECK(received[OTHER] == 3 && received[CLIENT] == 1 && last[CLIENT].data[34] == 3 &&
          last[CLIENT].data[35] == 1 && intact(last[CLIENT].data, last[CLIENT].length));

    /* The router answers ping on both addresses, reports an expired TTL and
     * refuses connections to itself. */
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_ICMP, 0xC0A80164, 0xC0A80001, 0, 64));
    CHECK(last[CLIENT].data[34] == 0 && last[CLIENT].data[22] == 64 &&
          mcf_get32(last[CLIENT].data + 26) == 0xC0A80001 && intact(last[CLIENT].data, 98));
    n = ip(p, CLIENT, gateway[1], MCF_UDP, 0xC0A80164, 0xC0A8000A, 33434, 40);
    p[22] = 1;
    mcf_put16(p + 24, 0);
    mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + 14, 20)));
    send(CLIENT, p, n);
    CHECK(last[CLIENT].data[34] == 11 && mcf_get32(last[CLIENT].data + 26) == 0xC0A80101);
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_TCP, 0xC0A80164, 0xC0A80101, 80, 20));
    CHECK(last[CLIENT].data[34] == 3 && last[CLIENT].data[35] == 3);
    /* traceroute to the router's far address is answered from that address. */
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_UDP, 0xC0A80164, 0xC0A80001, 33434, 40));
    CHECK(last[CLIENT].data[34] == 3 && last[CLIENT].data[35] == 3 &&
          mcf_get32(last[CLIENT].data + 26) == 0xC0A80001 && intact(last[CLIENT].data, last[CLIENT].length));

    /* Internet: public addresses go out, private ones and strangers do not. */
    clear();
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_TCP, 0xC0A80164, 0x01010101, 443, 40));
    CHECK(internet_count == 1 && mcf_get32(internet.data + 26) == 0xC0A80164);
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_TCP, 0xC0A80164, 0x0A000001, 443, 40));
    CHECK(internet_count == 1 && last[CLIENT].data[34] == 3 && last[CLIENT].data[35] == 13);
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_TCP, 0x05060708, 0x01010101, 443, 40));
    CHECK(internet_count == 1);

    /* DNS sent to the router is passed on, and the answer comes back from it. */
    send(CLIENT, p, ip(p, CLIENT, gateway[1], MCF_UDP, 0xC0A80164, 0xC0A80101, 53, 41));
    CHECK(internet_count == 2 && mcf_get32(internet.data + 30) == DNS &&
          intact(internet.data, internet.length));
    n = ip(p, OTHER, everyone, MCF_UDP, DNS, 0xC0A80164, 5555, 41);
    mcf_fabric_from_internet(f, internet.iface, p, n, now * MS);
    CHECK(mcf_get32(last[CLIENT].data + 26) == 0xC0A80101 && last[CLIENT].data[23] == MCF_UDP &&
          intact(last[CLIENT].data, last[CLIENT].length));

    /* The switch learns: unicast between two hosts is not seen by others,
     * and moving a VM to another port is noticed. */
    start();
    send(SERVER, p, arp(p, SERVER, 1, 0xC0A8000A, 0xC0A80064));
    CHECK(received[OTHER] == 1 && !received[CLIENT]);
    clear();
    n = ip(p, OTHER, macs[SERVER], MCF_UDP, 0xC0A80064, 0xC0A8000A, 7, 30);
    send(OTHER, p, n);
    CHECK(received[SERVER] == 1 && !received[OTHER] && !received[CLIENT]);

    uint8_t *end = guarded_end();
    CHECK(end != NULL);
    hostile(end);

    test_links();
    snprintf(path, sizeof path, "%s/multi-cloud-relay.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    test_jitter();
    test_backbone();
    hostile(end);
    test_routing(argv[1], end);
    test_failures();
    test_manual(argv[1]);
    test_mtu();
    test_long_way();
    test_tcp_probe();
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
