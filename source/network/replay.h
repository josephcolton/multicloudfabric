/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_REPLAY_H
#define MCF_REPLAY_H

#include "network/fabric.h"

/*
 * Repeats measured delays between regions of clouds in a running network. A recording has the
 * delays of each pair of regions at some times, usually one for each hour. At each of these
 * times, all pairs change at once. Only their delay does, and nothing else.
 */
typedef struct { char from[MCF_DEVICE_NAME], to[MCF_DEVICE_NAME]; } mcf_replay_pair;
typedef struct {
    int pair_count, step_count;
    mcf_replay_pair *pairs;
    int64_t *minutes;    /* when each step was measured, since 1970, in the time zone of the files */
    uint32_t *delays_us; /* one way: of all pairs for the first step, then the next. 0 if not known yet */
} mcf_recording;

enum { MCF_NO_TIME = -1, MCF_REPLAY_TIME = 14, MCF_MOST_STEPS = 20000, MCF_LEAST_HOUR_MS = 100, MCF_MOST_HOUR_MS = 3600000 };
int64_t mcf_replay_minutes(const char *text); /* reads "20250202-0500", or returns MCF_NO_TIME */
void mcf_replay_time(char out[MCF_REPLAY_TIME], int64_t minutes);

mcf_recording *mcf_recording_new(int pairs, int steps); /* NULL if it is too large */
void mcf_recording_free(mcf_recording *r);
int mcf_recording_write(const mcf_recording *r, const char *path);
mcf_recording *mcf_recording_read(const char *path); /* NULL if it cannot be read */

typedef struct mcf_replay mcf_replay;
typedef enum { MCF_REPLAY_NONE, MCF_REPLAY_READY, MCF_REPLAY_RUNNING, MCF_REPLAY_PAUSED, MCF_REPLAY_DONE, MCF_REPLAY_STATES } mcf_replay_state;
extern const char *const mcf_replay_names[MCF_REPLAY_STATES];
typedef struct {
    mcf_replay_state state; /* none: there is no recording */
    int64_t first, last;    /* of the recording */
    int64_t from, to;       /* what is replayed of it */
    int64_t hour_ms;        /* how long a measured hour lasts */
    int step, steps;        /* the present one counts from 1, of all from 'from' to 'to' */
    int64_t minutes;        /* when that was measured */
    int64_t since_ms;       /* how long ago it began */
    int pairs, missing;     /* of this network's regions: how many are in the recording, and are not */
} mcf_replay_status;

/* Both must outlive it. */
mcf_replay *mcf_replay_new(const mcf_topology *t, mcf_fabric *f);
void mcf_replay_free(mcf_replay *r);
/* Takes over the recording, or frees it if something is wrong. Returns what that is, or NULL. */
const char *mcf_replay_load(mcf_replay *r, mcf_recording *recording);
/* From and to are times, or MCF_NO_TIME for the first and last. */
const char *mcf_replay_start(mcf_replay *r, int64_t from, int64_t to, int64_t hour_ms, int64_t now);
const char *mcf_replay_pause(mcf_replay *r, int on, int64_t now);
const char *mcf_replay_jump(mcf_replay *r, int64_t minutes, int64_t now); /* to what was measured then */
void mcf_replay_stop(mcf_replay *r); /* and gives the paths the delays that they had before */
mcf_replay_status mcf_replay_now(const mcf_replay *r, int64_t now);

int64_t mcf_replay_next(const mcf_replay *r); /* when something is to be done, or INT64_MAX */
void mcf_replay_run(mcf_replay *r, int64_t now); /* does what is due */

#endif
