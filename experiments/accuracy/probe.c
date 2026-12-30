/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Sends numbered frames into one end of a link and receives them at the other, and
 * writes down when. Both ends are in this one program, so there is only one clock.
 *
 *   probe wire A.sock B.sock ...   the two hosts of a MCFabric network, connected as QEMU would
 *   probe packet IFACE IFACE ...   two network interfaces of Linux, for Traffic Control
 *   ... SIZE GAP_NS COUNT WAIT_MS OUTPUT
 *
 * SIZE is that of an Ethernet frame without its checksum. A frame is sent every GAP_NS. WAIT_MS
 * is how long to wait for the last ones. Both threads check the time and the socket without
 * ever sleeping, so that the waits of the system are not measured. OUTPUT gets a line for each
 * frame: when it was meant to be sent, when it was sent, and when it arrived, in ns, or -1,
 * as the how-manieth, and for how long
 * the receiver had not looked before that. If the system stopped the receiver, the frame may have
 * been there earlier.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/net.h"
#include "platform/system.h"

#ifdef __linux__
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/socket.h>
#endif

enum { TYPE = 0x88B5 /* set aside for local experiments */, HEADER = 14, MARK = 0x4d434650, LEAST = HEADER + 12, MOST = 9014 };

typedef struct { int64_t meant, sent, arrived, unseen; long order; } record;
static record *records;
static long count, arrived, twice;
static int64_t gap;
static int size, wire;
static mcf_socket ends[2];
static atomic_int finished, failed;

static void put32(uint8_t *p, uint32_t x) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(x >> (24 - 8 * i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int make_frame(uint8_t *p, int from, uint32_t number)
{
    const uint8_t macs[2][6] = {{2, 0, 0, 0, 0, 1}, {2, 0, 0, 0, 0, 2}};
    uint8_t *f = p + (wire ? 4 : 0);
    if (wire)
        put32(p, (uint32_t)size);
    memcpy(f, macs[!from], 6);
    memcpy(f + 6, macs[from], 6);
    f[12] = TYPE >> 8;
    f[13] = TYPE & 0xff;
    put32(f + HEADER, MARK);
    put32(f + HEADER + 4, number);
    return size + (wire ? 4 : 0);
}

static int send_all(mcf_socket s, const uint8_t *p, int n)
{
#ifdef __linux__
    if (!wire) { /* a full queue is an error here, but only means that the frame was dropped */
        while (send(s, p, (size_t)n, MSG_DONTWAIT) < 0)
            if (errno == ENOBUFS)
                break;
            else if (errno != EAGAIN)
                return 0;
        return 1;
    }
#endif
    while (n) {
        const int k = mcf_net_send(s, p, (size_t)n);
        if (k == MCF_IO_CLOSED)
            return 0;
        if (k > 0) {
            p += k;
            n -= k;
        }
    }
    return 1;
}

static void got(const uint8_t *f, int n, int64_t now, int64_t unseen)
{
    if (n < LEAST || (f[12] << 8 | f[13]) != TYPE || get32(f + HEADER) != MARK || f[11] != 1)
        return;
    const uint32_t number = get32(f + HEADER + 4);
    if (number >= (uint32_t)count)
        return;
    if (records[number].arrived >= 0) {
        twice++;
        return;
    }
    records[number].arrived = now;
    records[number].unseen = unseen;
    records[number].order = arrived++;
}

static void *receive(void *unused)
{
    static uint8_t data[1 << 20];
    size_t have = 0;
    int64_t now = mcf_clock_ns();
    (void)unused;
    while (!finished) {
        const int64_t before = now;
        const int n = mcf_net_receive(ends[1], data + have, sizeof data - have);
        now = mcf_clock_ns();
        if (n == MCF_IO_AGAIN)
            continue;
        if (n <= 0) {
            failed = 1;
            break;
        }
        if (!wire) {
            got(data, n, now, now - before);
            continue;
        }
        size_t at = 0;
        have += (size_t)n;
        while (have - at >= 4 && have - at - 4 >= get32(data + at)) {
            got(data + at + 4, (int)get32(data + at), now, now - before);
            at += 4 + get32(data + at);
        }
        memmove(data, data + at, have -= at);
    }
    return NULL;
}

static mcf_socket open_end(const char *name)
{
    if (wire)
        return mcf_net_connect_file(name);
#ifdef __linux__
    struct sockaddr_ll at = {.sll_family = AF_PACKET, .sll_protocol = htons(TYPE), .sll_ifindex = (int)if_nametoindex(name)};
    const int s = socket(AF_PACKET, SOCK_RAW, htons(TYPE)), much = 256 << 20;
    if (s < 0 || !at.sll_ifindex || bind(s, (struct sockaddr *)&at, sizeof at) != 0 || fcntl(s, F_SETFL, O_NONBLOCK) != 0 ||
        /* Frames that Traffic Control holds count as unsent, and would stop the sender. */
        setsockopt(s, SOL_SOCKET, SO_SNDBUFFORCE, &much, sizeof much) != 0 ||
        setsockopt(s, SOL_SOCKET, SO_RCVBUFFORCE, &much, sizeof much) != 0)
        return MCF_NO_SOCKET;
    return s;
#else
    return MCF_NO_SOCKET;
#endif
}

int main(int argc, char **argv)
{
    static uint8_t frame[MOST + 4];
    pthread_t thread;
    if (argc != 9) {
        fprintf(stderr, "usage: probe wire|packet A B SIZE GAP_NS COUNT WAIT_MS OUTPUT\n");
        return 2;
    }
    wire = !strcmp(argv[1], "wire");
    size = atoi(argv[4]);
    gap = strtoll(argv[5], NULL, 10);
    count = strtol(argv[6], NULL, 10);
    const int wait = atoi(argv[7]);
    if (size < LEAST || size > MOST || gap < 0 || count < 1 || !(records = malloc((size_t)count * sizeof *records)) || !mcf_net_start())
        return 2;
    for (long i = 0; i < count; i++)
        records[i] = (record){.unseen = 0, .sent = -1, .arrived = -1, .order = -1};
    for (int i = 0; i < 2; i++)
        if ((ends[i] = open_end(argv[2 + i])) == MCF_NO_SOCKET) {
            fprintf(stderr, "probe: cannot open %s\n", argv[2 + i]);
            return 1;
        }
    mcf_sleep(300);
    /* So that a switch knows where both are. */
    if (!send_all(ends[1], frame, make_frame(frame, 1, 0)))
        return 1;
    mcf_sleep(wait > 1000 ? 1000 : (unsigned)wait);
    if (pthread_create(&thread, NULL, receive, NULL) != 0)
        return 1;
    mcf_sleep(50);
    const int64_t start = mcf_clock_ns();
    for (long i = 0; i < count && !failed; i++) {
        const int n = make_frame(frame, 0, (uint32_t)i);
        records[i].meant = start + i * gap;
        while ((records[i].sent = mcf_clock_ns()) < records[i].meant) {}
        if (!send_all(ends[0], frame, n))
            failed = 1;
    }
    mcf_sleep((unsigned)wait);
    finished = 1;
    pthread_join(thread, NULL);
    FILE *f = fopen(argv[8], "w");
    if (!f)
        return 1;
    fprintf(f, "meant,sent,arrived,order,unseen\n");
    for (long i = 0; i < count; i++)
        fprintf(f, "%" PRId64 ",%" PRId64 ",%" PRId64 ",%ld,%" PRId64 "\n", records[i].meant - start, records[i].sent - start,
                records[i].arrived < 0 ? -1 : records[i].arrived - start, records[i].order, records[i].unseen);
    const int bad = fclose(f) != 0 || failed;
    printf("sent %ld, arrived %ld, twice %ld%s\n", count, arrived, twice, bad ? ", FAILED" : "");
    return bad;
}
