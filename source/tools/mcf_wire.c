/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Joins two QEMU virtual machines with a virtual network cable. */
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/transport/wire.h"
#include "platform/net.h"

static volatile sig_atomic_t stopping;
static void on_signal(int number) { (void)number; stopping = 1; }

static int parse_port(const char *text, uint16_t *port)
{
    char *end;
    long n = strtol(text, &end, 10);
    if (end == text || *end || n < 0 || n > 65535)
        return 0;
    *port = (uint16_t)n;
    return 1;
}

static void print_stats(const mcf_wire *w)
{
    for (int i = 0; i < 2; i++) {
        mcf_wire_stats s = mcf_wire_get_stats(w, i);
        printf("%c: in %" PRIu64 " frames / %" PRIu64 " bytes, out %" PRIu64
               " frames / %" PRIu64 " bytes, dropped %" PRIu64
               ", bad streams %" PRIu64 "\n",
               'A' + i, s.frames_in, s.bytes_in, s.frames_out, s.bytes_out,
               s.dropped, s.bad_streams);
    }
}

int main(int argc, char **argv)
{
    uint16_t ports[2] = {0, 0};
    if ((argc != 1 && argc != 3) ||
        (argc == 3 && (!parse_port(argv[1], &ports[0]) ||
                       !parse_port(argv[2], &ports[1])))) {
        fprintf(stderr, "usage: mcf-wire [port-a port-b]\n"
                        "With no ports, or port 0, free ports are chosen.\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#ifdef SIGBREAK
    signal(SIGBREAK, on_signal); /* Ctrl+Break, also sent by the test script */
#endif

    if (!mcf_net_start()) {
        fprintf(stderr, "mcf-wire: cannot start networking\n");
        return 1;
    }
    mcf_wire *w = mcf_wire_open(ports);
    if (!w) {
        fprintf(stderr, "mcf-wire: cannot open ports on 127.0.0.1\n");
        mcf_net_stop();
        return 1;
    }
    printf("ports %u %u\n", (unsigned)ports[0], (unsigned)ports[1]);

    int was[2] = {0, 0}, ok = 1;
    while (!stopping && (ok = mcf_wire_run_once(w, 200)) != 0) {
        for (int i = 0; i < 2; i++) {
            int now = mcf_wire_get_stats(w, i).connected;
            if (now != was[i])
                printf("%c %s\n", 'A' + i, now ? "connected" : "disconnected");
            was[i] = now;
        }
    }
    print_stats(w);
    mcf_wire_close(w);
    mcf_net_stop();
    return ok ? 0 : 1;
}
