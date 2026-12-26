/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_SCHEDULE_H
#define MCF_SCHEDULE_H

#include "network/fabric.h"

/*
 * Changes a running network at set times: what fails, is repaired, gets slower, or begins
 * to send. It remembers how things were, so that the same schedule can run again and
 * again under the same conditions.
 */
typedef struct mcf_schedule mcf_schedule;

/* Carries out words such as "link|r1.int2|down". Returns what is wrong, or NULL. */
typedef const char *(*mcf_schedule_act)(void *context, const char *what);

typedef enum { MCF_EVENT_WAITING, MCF_EVENT_DONE, MCF_EVENT_FAILED, MCF_EVENT_LATE /* added after its time */ } mcf_event_state;
typedef struct {
    mcf_event set;
    int id; /* stays the same while others come and go */
    mcf_event_state state;
    const char *note; /* why it failed, or "" */
} mcf_event_status;

typedef enum { MCF_SCHEDULE_OFF, MCF_SCHEDULE_RUNNING, MCF_SCHEDULE_DONE } mcf_schedule_state;

/* Begins with the events of the topology, which must outlive it, as must the fabric. */
mcf_schedule *mcf_schedule_new(const mcf_topology *t, mcf_fabric *f, mcf_schedule_act act, void *context);
void mcf_schedule_free(mcf_schedule *s);

/* Starts from the beginning. If it ran before, everything is put back first. */
const char *mcf_schedule_start(mcf_schedule *s, int64_t now);
/* Ends it, and puts back what it changed: links, paths, devices, and streams that it started. */
void mcf_schedule_stop(mcf_schedule *s, int64_t now);
mcf_schedule_state mcf_schedule_now(const mcf_schedule *s, int64_t now, int64_t *elapsed_ns);

const char *mcf_schedule_add(mcf_schedule *s, const mcf_event *e, int64_t now);
const char *mcf_schedule_remove(mcf_schedule *s, int id);
/* In the order of time: 'i' counts from 0 until this returns 0. */
int mcf_schedule_event(const mcf_schedule *s, int i, mcf_event_status *out);

int64_t mcf_schedule_next(const mcf_schedule *s); /* when something is to be done, or INT64_MAX */
void mcf_schedule_run(mcf_schedule *s, int64_t now); /* does what is due */

#endif
