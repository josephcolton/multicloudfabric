/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/schedule.h"

#include <stdlib.h>
#include <string.h>

/* How something was before the schedule changed it. */
typedef struct { mcf_pipe *pipe; mcf_link_settings settings; int cut; } old_pipe;
typedef struct { int device, on; } old_power;
typedef struct { int device; char name[sizeof ((mcf_flow *)0)->name]; } stream;

struct mcf_schedule {
    const mcf_topology *t;
    mcf_fabric *f;
    mcf_schedule_act act;
    void *context;
    mcf_event_status events[MCF_MAX_EVENTS]; /* in the order of time */
    int count, last_id;
    int on;
    int64_t started, ended; /* ended: when its last event was, or 0 */
    old_pipe pipes[4 * MCF_MAX_EVENTS];
    old_power powers[MCF_MAX_EVENTS];
    stream streams[MCF_MAX_STREAMS]; /* that it started */
    int pipe_count, power_count, stream_count;
};

mcf_schedule *mcf_schedule_new(const mcf_topology *t, mcf_fabric *f, mcf_schedule_act act, void *context)
{
    mcf_schedule *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->t = t;
    s->f = f;
    s->act = act;
    s->context = context;
    for (int i = 0; i < t->event_count; i++)
        mcf_schedule_add(s, &t->events[i], 0);
    return s;
}

void mcf_schedule_free(mcf_schedule *s) { free(s); }

static int64_t due(const mcf_schedule *s, int i) { return s->started + s->events[i].set.at_ms * 1000000; }

const char *mcf_schedule_add(mcf_schedule *s, const mcf_event *e, int64_t now)
{
    int i = s->count;
    if (i == MCF_MAX_EVENTS)
        return "there are too many events";
    for (; i && s->events[i - 1].set.at_ms > e->at_ms; i--)
        s->events[i] = s->events[i - 1];
    s->events[i] = (mcf_event_status){*e, ++s->last_id, MCF_EVENT_WAITING, ""};
    s->count++;
    if (s->on && due(s, i) < now)
        s->events[i].state = MCF_EVENT_LATE;
    else
        s->ended = 0;
    return NULL;
}

const char *mcf_schedule_remove(mcf_schedule *s, int id)
{
    for (int i = 0; i < s->count; i++)
        if (s->events[i].id == id) {
            memmove(&s->events[i], &s->events[i + 1], (size_t)(--s->count - i) * sizeof *s->events);
            return NULL;
        }
    return "there is no event of that number";
}

int mcf_schedule_event(const mcf_schedule *s, int i, mcf_event_status *out)
{
    if (i < 0 || i >= s->count)
        return 0;
    *out = s->events[i];
    return 1;
}

static int first_waiting(const mcf_schedule *s)
{
    for (int i = 0; s->on && i < s->count; i++)
        if (s->events[i].state == MCF_EVENT_WAITING)
            return i;
    return -1;
}

int64_t mcf_schedule_next(const mcf_schedule *s)
{
    const int i = first_waiting(s);
    return i < 0 ? INT64_MAX : due(s, i);
}

mcf_schedule_state mcf_schedule_now(const mcf_schedule *s, int64_t now, int64_t *elapsed)
{
    const int waiting = first_waiting(s) >= 0;
    *elapsed = !s->on ? 0 : (waiting || !s->ended ? now : s->ended) - s->started;
    return !s->on ? MCF_SCHEDULE_OFF : waiting ? MCF_SCHEDULE_RUNNING : MCF_SCHEDULE_DONE;
}

/* --- Putting things back ------------------------------------------------------- */

static void keep_pipe(mcf_schedule *s, mcf_pipe *p)
{
    for (int i = 0; i < s->pipe_count; i++)
        if (s->pipes[i].pipe == p)
            return;
    if (s->pipe_count < (int)(sizeof s->pipes / sizeof *s->pipes))
        s->pipes[s->pipe_count++] = (old_pipe){p, p->settings, p->down & MCF_CUT};
}

static void keep_power(mcf_schedule *s, int device)
{
    for (int i = 0; i < s->power_count; i++)
        if (s->powers[i].device == device)
            return;
    /* A region whose cloud is off counts as on here, if it was not turned off by itself. */
    if (s->power_count < MCF_MAX_EVENTS)
        s->powers[s->power_count++] = (old_power){device, mcf_fabric_switched_on(s->f, device)};
}

/* Remembers what an event is about to change. */
static void keep(mcf_schedule *s, const char *what)
{
    char text[sizeof s->events->set.what], *word[3] = {text, "", ""};
    strcpy(text, what);
    for (int i = 1; i < 3; i++) {
        char *next = strchr(word[i - 1], '|');
        if (!next)
            break;
        *next = '\0';
        word[i] = next + 1;
    }
    word[2][strcspn(word[2], "|")] = '\0';
    if (!strcmp(word[0], "link")) {
        const int i = mcf_topology_find(s->t, word[1]);
        if (i >= 0 && s->t->ifaces[i].link >= 0) {
            keep_pipe(s, mcf_fabric_link(s->f, i));
            keep_pipe(s, mcf_fabric_link(s->f, mcf_topology_peer(s->t, i)));
        }
    } else if (!strcmp(word[0], "path") || !strcmp(word[0], "oneway")) {
        const int a = mcf_topology_region(s->t, word[1]), b = mcf_topology_region(s->t, word[2]);
        if (a >= 0 && b >= 0) {
            keep_pipe(s, mcf_fabric_path(s->f, a, b));
            keep_pipe(s, mcf_fabric_path(s->f, b, a));
        }
    } else if (!strcmp(word[0], "power")) {
        for (int d = 0; d < s->t->device_count; d++)
            if (!strcmp(s->t->devices[d].name, word[1]))
                keep_power(s, d);
    }
}

static int is_sending(const mcf_flow_status *x) { return x->state == MCF_STREAM_WAITING || x->state == MCF_STREAM_RUNNING; }

/* Does an event, and notes which streams it started. */
static const char *perform(mcf_schedule *s, const char *what, int64_t now)
{
    if (strncmp(what, "traffic|", 8) != 0) {
        keep(s, what);
        return s->act(s->context, what);
    }
    uint8_t before[MCF_MAX_STREAMS] = {0};
    mcf_flow_status x;
    for (int i = 0; i < MCF_MAX_STREAMS && mcf_traffic_stream(mcf_fabric_traffic(s->f, now), i, now, &x); i++)
        before[i] = (uint8_t)is_sending(&x);
    const char *wrong = s->act(s->context, what);
    for (int i = 0; i < MCF_MAX_STREAMS && mcf_traffic_stream(mcf_fabric_traffic(s->f, now), i, now, &x); i++) {
        int known = before[i] || !is_sending(&x);
        for (int k = 0; k < s->stream_count; k++)
            known |= s->streams[k].device == x.set.device && !strcmp(s->streams[k].name, x.set.name);
        if (known || s->stream_count == MCF_MAX_STREAMS)
            continue;
        stream *to = &s->streams[s->stream_count++];
        to->device = x.set.device;
        strcpy(to->name, x.set.name);
    }
    return wrong;
}

static void put_back(mcf_schedule *s, int64_t now)
{
    for (int i = 0; i < s->stream_count; i++)
        mcf_traffic_switch(mcf_fabric_traffic(s->f, now), s->streams[i].device, s->streams[i].name, 0, now);
    for (int i = 0; i < s->pipe_count; i++) {
        mcf_pipe *p = s->pipes[i].pipe;
        p->settings = s->pipes[i].settings;
        p->down = (p->down & ~MCF_CUT) | s->pipes[i].cut;
    }
    for (int i = 0; i < s->power_count; i++)
        if (mcf_fabric_switched_on(s->f, s->powers[i].device) != s->powers[i].on)
            mcf_fabric_power(s->f, s->powers[i].device, s->powers[i].on, now);
    if (s->pipe_count || s->power_count) {
        mcf_fabric_cut(s->f, now);
        mcf_fabric_settle(s->f, now);
    }
    s->stream_count = s->pipe_count = s->power_count = 0;
}

/* --- Running it ------------------------------------------------------------------ */

const char *mcf_schedule_start(mcf_schedule *s, int64_t now)
{
    if (!s->count)
        return "there are no events; add one first";
    put_back(s, now);
    for (int i = 0; i < s->count; i++) {
        s->events[i].state = MCF_EVENT_WAITING;
        s->events[i].note = "";
    }
    s->on = 1;
    s->started = now;
    s->ended = 0;
    return NULL;
}

void mcf_schedule_stop(mcf_schedule *s, int64_t now)
{
    put_back(s, now);
    s->on = 0;
    for (int i = 0; i < s->count; i++) {
        s->events[i].state = MCF_EVENT_WAITING;
        s->events[i].note = "";
    }
}

void mcf_schedule_run(mcf_schedule *s, int64_t now)
{
    for (int i; (i = first_waiting(s)) >= 0 && due(s, i) <= now;) {
        const char *wrong = perform(s, s->events[i].set.what, now);
        s->events[i].state = wrong ? MCF_EVENT_FAILED : MCF_EVENT_DONE;
        s->events[i].note = wrong ? wrong : "";
        s->ended = due(s, i);
    }
}
