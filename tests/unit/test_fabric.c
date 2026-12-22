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

enum { DNS = 0xC0000203, CLIENT = 0, SERVER, OTHER, HOSTS };

typedef struct { uint8_t data[1600]; size_t length; int iface; } packet;
static packet last[HOSTS], internet;
static int received[HOSTS], internet_count, ifaces[HOSTS];
static mcf_topology *t;
static mcf_fabric *f;
static int64_t now = 1000;
static const uint8_t macs[HOSTS][6] = {{0x52, 0x54, 0, 0, 0, 1}, {0x52, 0x54, 0, 0, 0, 2},
                                       {0x52, 0x54, 0, 0, 0, 3}};
static const uint8_t everyone[6] = {255, 255, 255, 255, 255, 255};
static uint8_t gateway[2][6]; /* the router's MAC on the server's and client's LAN */

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context;
    for (int i = 0; i < HOSTS; i++)
        if (ifaces[i] == iface) {
            memcpy(last[i].data, frame, n);
            last[i].length = n;
            received[i]++;
        }
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context;
    internet.iface = device;
    memcpy(internet.data, frame, n);
    internet.length = n;
    internet_count++;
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

static void clear(void)
{
    memset(received, 0, sizeof received);
    internet_count = 0;
}

static void send(int host, const uint8_t *frame, size_t n)
{
    mcf_fabric_from_host(f, ifaces[host], frame, n, now);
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
    mcf_fabric_callbacks callbacks = {to_host, to_internet};
    mcf_fabric_free(f);
    f = mcf_fabric_new(t, &callbacks, NULL, DNS);
    clear();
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
    snprintf(path, sizeof path, "%s/small-network.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    ifaces[CLIENT] = mcf_topology_find(t, "client");
    ifaces[SERVER] = mcf_topology_find(t, "server");
    ifaces[OTHER] = mcf_topology_find(t, "other");
    memcpy(gateway[0], t->ifaces[mcf_topology_find(t, "r1.int2")].mac, 6);
    memcpy(gateway[1], t->ifaces[mcf_topology_find(t, "r1.int3")].mac, 6);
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
        mcf_fabric_tick(f, now += 1001);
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
    mcf_fabric_from_internet(f, internet.iface, p, n, now);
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

    /* Damaged and hostile packets do nothing worse than disappear. */
    srand(1);
    uint8_t *end = guarded_end();
    CHECK(end != NULL);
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
        mcf_fabric_from_internet(f, internet.iface, end - n, n, now);
        if (i % 100 == 0)
            mcf_fabric_tick(f, now += 300);
    }
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
