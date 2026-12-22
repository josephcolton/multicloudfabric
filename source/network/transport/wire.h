/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_WIRE_H
#define MCF_WIRE_H

#include <stdint.h>

/*
 * A wire joins two virtual machines like a network cable. Each end is a TCP
 * port on 127.0.0.1 that one QEMU "stream" network card connects to.
 *
 * When a receiver is slow, the wire stops reading from the sender rather than
 * losing frames. Frames sent while the other end is unplugged are dropped.
 */
typedef struct mcf_wire mcf_wire;

typedef struct {
    int connected;
    uint64_t frames_in, bytes_in;   /* received from this end's VM */
    uint64_t frames_out, bytes_out; /* queued for this end's VM */
    uint64_t dropped;               /* from this end, with no VM at the other */
    uint64_t bad_streams;           /* disconnected for sending invalid data */
} mcf_wire_stats;

/* Opens both ports. A port of 0 is replaced by a free one. NULL on failure. */
mcf_wire *mcf_wire_open(uint16_t ports[2]);
void mcf_wire_close(mcf_wire *w);
/* Waits up to timeout_ms, then moves whatever can be moved. 0 on failure. */
int mcf_wire_run_once(mcf_wire *w, int timeout_ms);
mcf_wire_stats mcf_wire_get_stats(const mcf_wire *w, int end);

#endif
