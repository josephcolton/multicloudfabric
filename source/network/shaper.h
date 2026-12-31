/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_SHAPER_H
#define MCF_SHAPER_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * Adds delay, jitter, loss and a rate limit to frames. A pipe is one direction
 * of a link. A frame first waits its turn to be sent at the pipe's rate, then
 * spends the delay in flight. Frames are never reordered within a pipe.
 *
 * With jitter, the delay wanders between its limits, and every delay between
 * them is as likely. It never falls as fast as time passes, so no frame catches
 * up with the one before it, and none has to be held back, which would make the
 * mean delay longer than what was set.
 *
 * Times are in nanoseconds and supplied by the caller, so tests can use a
 * simulated clock.
 */
enum { MCF_CUT = 1 /* the cable */, MCF_OFF = 2 /* a device at either end */ };
typedef struct {
    mcf_link_settings settings; /* may be changed at any time */
    int down;                   /* 0, or why nothing passes: these added together */
    uint64_t passed, lost, dropped; /* frames: delivered, lost on purpose, or
                                       dropped because of a full queue, a cut,
                                       or being too big */
    uint64_t bytes, delayed_us; /* of the frames delivered: their size, and the time
                                   that they spent here, all together */
    int64_t free_at, last_due;
    int64_t jitter_at; /* when the delay was as follows */
    double jitter;     /* from -1, the shortest delay, to 1, the longest */
    int jitter_way;    /* 1 while it grows, -1 while it shrinks, 0 before the first frame */
    size_t in_flight; /* bytes */
    unsigned frames;
} mcf_pipe;

typedef struct {
    int64_t due, since; /* since: when it came */
    uint64_t order;
    mcf_pipe *pipe;
    int target; /* for the caller */
    size_t length;
    uint8_t data[];
} mcf_shaped_frame;

typedef struct {
    mcf_shaped_frame **heap;
    size_t count, limit;
    uint64_t order, random;
} mcf_shaper;

/* Frames wait at most this long for their turn, unless the settings say
 * otherwise, or for 32 full-size frames if that takes longer. Beyond it they
 * are dropped, as a real router with a full queue would. */
#define MCF_QUEUE_NS 100000000

void mcf_shaper_init(mcf_shaper *s, uint64_t seed);
void mcf_shaper_free(mcf_shaper *s);
/* Returns 1 if the frame should be delivered at once, or 0 if the shaper kept
 * a copy or dropped it. */
int mcf_shaper_push(mcf_shaper *s, mcf_pipe *p, int target, const uint8_t *frame, size_t length,
                    int64_t now);
int64_t mcf_shaper_next(const mcf_shaper *s); /* when a frame is due, or INT64_MAX */
/* Takes the next frame due by 'now', or NULL. The caller frees it. */
mcf_shaped_frame *mcf_shaper_pop(mcf_shaper *s, int64_t now);

#endif
