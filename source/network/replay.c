/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/replay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const mcf_replay_names[MCF_REPLAY_STATES] = {"none", "ready", "running", "paused", "done"};
static const char magic[8] = "MCFRTT1";
enum { MOST_VALUES = 100000000, HOUR = 60 /* minutes */ };
#define LONGEST_US 60000000u /* as for links */

/* --- Times ---------------------------------------------------------------------- */

/* Days since 1970 in the Gregorian calendar. Years begin in March here, so that leap days come last. */
static int64_t days(int64_t year, int month, int day)
{
    year -= month <= 2;
    const int64_t cycle = year / 400, of_cycle = year % 400, of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return cycle * 146097 + of_cycle * 365 + of_cycle / 4 - of_cycle / 100 + of_year - 719468;
}

void mcf_replay_time(char out[MCF_REPLAY_TIME], int64_t minutes)
{
    const int64_t day = minutes / 1440, z = day + 719468, cycle = z / 146097, of_cycle = z % 146097;
    const int64_t year = (of_cycle - of_cycle / 1460 + of_cycle / 36524 - of_cycle / 146096) / 365;
    const int of_year = (int)(of_cycle - (365 * year + year / 4 - year / 100)), m = (5 * of_year + 2) / 153;
    const int month = m < 10 ? m + 3 : m - 9;
    char text[48];
    snprintf(text, sizeof text, "%04d%02d%02d-%02d%02d", (int)(year + cycle * 400 + (month <= 2)), month, of_year - (153 * m + 2) / 5 + 1,
             (int)(minutes % 1440 / 60), (int)(minutes % 60));
    memcpy(out, text, MCF_REPLAY_TIME - 1);
    out[MCF_REPLAY_TIME - 1] = '\0';
}

int64_t mcf_replay_minutes(const char *text)
{
    int year, month, day, hour, minute, end = 0;
    char again[MCF_REPLAY_TIME];
    if (strspn(text, "0123456789") != 8 || text[8] != '-' || strspn(text + 9, "0123456789") != 4 ||
        sscanf(text, "%4d%2d%2d-%2d%2d%n", &year, &month, &day, &hour, &minute, &end) != 5 || text[end] || year < 1970 ||
        month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59)
        return MCF_NO_TIME;
    const int64_t minutes = days(year, month, day) * 1440 + hour * 60 + minute;
    mcf_replay_time(again, minutes); /* there is no 30 February */
    return strcmp(again, text) ? MCF_NO_TIME : minutes;
}

/* --- Recordings ------------------------------------------------------------------- */

mcf_recording *mcf_recording_new(int pairs, int steps)
{
    if (pairs < 1 || steps < 1 || steps > MCF_MOST_STEPS || (int64_t)pairs * steps > MOST_VALUES)
        return NULL;
    mcf_recording *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->pair_count = pairs;
    r->step_count = steps;
    r->pairs = calloc((size_t)pairs, sizeof *r->pairs);
    r->minutes = calloc((size_t)steps, sizeof *r->minutes);
    r->delays_us = calloc((size_t)pairs * (size_t)steps, sizeof *r->delays_us);
    if (r->pairs && r->minutes && r->delays_us)
        return r;
    mcf_recording_free(r);
    return NULL;
}

void mcf_recording_free(mcf_recording *r)
{
    if (r) {
        free(r->pairs);
        free(r->minutes);
        free(r->delays_us);
    }
    free(r);
}

int mcf_recording_write(const mcf_recording *r, const char *path)
{
    FILE *f = fopen(path, "wb");
    const int32_t counts[2] = {r->pair_count, r->step_count};
    const size_t pairs = (size_t)r->pair_count, steps = (size_t)r->step_count;
    if (!f)
        return 0;
    const int ok = fwrite(magic, sizeof magic, 1, f) == 1 && fwrite(counts, sizeof counts, 1, f) == 1 &&
                   fwrite(r->pairs, sizeof *r->pairs, pairs, f) == pairs && fwrite(r->minutes, sizeof *r->minutes, steps, f) == steps &&
                   fwrite(r->delays_us, sizeof *r->delays_us, pairs * steps, f) == pairs * steps;
    return fclose(f) == 0 && ok;
}

mcf_recording *mcf_recording_read(const char *path)
{
    FILE *f = fopen(path, "rb");
    char start[sizeof magic];
    int32_t counts[2];
    if (!f)
        return NULL;
    mcf_recording *r = fread(start, sizeof start, 1, f) == 1 && !memcmp(start, magic, sizeof magic) && fread(counts, sizeof counts, 1, f) == 1
                           ? mcf_recording_new(counts[0], counts[1]) : NULL;
    if (r) {
        const size_t pairs = (size_t)r->pair_count, steps = (size_t)r->step_count;
        int ok = fread(r->pairs, sizeof *r->pairs, pairs, f) == pairs && fread(r->minutes, sizeof *r->minutes, steps, f) == steps &&
                 fread(r->delays_us, sizeof *r->delays_us, pairs * steps, f) == pairs * steps && fgetc(f) == EOF;
        for (size_t i = 0; ok && i < pairs; i++)
            ok = memchr(r->pairs[i].from, 0, sizeof r->pairs[i].from) && memchr(r->pairs[i].to, 0, sizeof r->pairs[i].to);
        for (size_t i = 0; ok && i < steps; i++)
            ok = r->minutes[i] >= 0 && r->minutes[i] < INT32_MAX && (!i || r->minutes[i] > r->minutes[i - 1]);
        for (size_t i = 0; ok && i < pairs * steps; i++)
            ok = r->delays_us[i] <= LONGEST_US;
        if (!ok) {
            mcf_recording_free(r);
            r = NULL;
        }
    }
    fclose(f);
    return r;
}

/* --- Replaying ---------------------------------------------------------------------- */

/* One that this network has, and its delay before the replay. */
typedef struct { int pair; mcf_pipe *pipe; uint64_t delay_us; int impaired; } path;

struct mcf_replay {
    const mcf_topology *t;
    mcf_fabric *f;
    mcf_recording *recording;
    mcf_replay_state state;
    path *paths;
    int path_count, missing;
    int first, last, step; /* steps of the recording */
    int64_t hour_ms;
    int64_t since;  /* when the present step began, or would have */
    int64_t paused; /* when it was paused */
};

mcf_replay *mcf_replay_new(const mcf_topology *t, mcf_fabric *f)
{
    mcf_replay *r = calloc(1, sizeof *r);
    if (r) {
        r->t = t;
        r->f = f;
    }
    return r;
}

void mcf_replay_free(mcf_replay *r)
{
    if (r) {
        mcf_recording_free(r->recording);
        free(r->paths);
    }
    free(r);
}

static int is_active(const mcf_replay *r) { return r->state >= MCF_REPLAY_RUNNING; }

const char *mcf_replay_load(mcf_replay *r, mcf_recording *recording)
{
    const char *wrong = !recording ? "the measurements cannot be read; load them again" :
                        is_active(r) ? "stop the replay first" : NULL;
    path *paths = wrong ? NULL : calloc((size_t)recording->pair_count, sizeof *paths);
    int count = 0, wanted = 0;
    if (!wrong && !paths)
        wrong = "there is not enough memory";
    for (int i = 0; !wrong && i < recording->pair_count; i++) {
        const int a = mcf_topology_region(r->t, recording->pairs[i].from), b = mcf_topology_region(r->t, recording->pairs[i].to);
        if (a >= 0 && b >= 0 && a != b && r->t->ifaces[a].device == r->t->ifaces[b].device)
            paths[count++] = (path){.pair = i, .pipe = mcf_fabric_path(r->f, a, b)};
    }
    if (!wrong && !count)
        wrong = "the measurements have none of this network's regions";
    if (wrong) {
        mcf_recording_free(recording);
        free(paths);
        return wrong;
    }
    for (int d = 0; d < r->t->device_count; d++) {
        int regions = 0;
        for (int i = 0; r->t->devices[d].type == MCF_BACKBONE && i < r->t->iface_count; i++)
            regions += r->t->ifaces[i].device == d;
        wanted += regions * (regions - 1);
    }
    mcf_recording_free(r->recording);
    free(r->paths);
    r->recording = recording;
    r->paths = paths;
    r->path_count = count;
    r->missing = wanted > count ? wanted - count : 0;
    r->first = 0;
    r->last = recording->step_count - 1;
    r->state = MCF_REPLAY_READY;
    return NULL;
}

static void apply(mcf_replay *r, int step)
{
    r->step = step;
    for (int i = 0; i < r->path_count; i++) {
        const uint32_t delay = r->recording->delays_us[(size_t)step * (size_t)r->recording->pair_count + (size_t)r->paths[i].pair];
        mcf_link_settings *s = &r->paths[i].pipe->settings;
        if (!delay) /* it was not measured before this */
            continue;
        s->delay_us = delay;
        s->impaired = 1;
    }
}

/* How long a step lasts: until the next one was measured, or an hour if it is the last. */
static int64_t length(const mcf_replay *r, int step)
{
    const int64_t *m = r->recording->minutes, minutes = step < r->last ? m[step + 1] - m[step] : HOUR;
    return (int64_t)((double)minutes / HOUR * (double)r->hour_ms * 1e6 + 0.5);
}

const char *mcf_replay_start(mcf_replay *r, int64_t from, int64_t to, int64_t hour_ms, int64_t now)
{
    if (r->state == MCF_REPLAY_NONE)
        return "load measurements first";
    const int64_t *m = r->recording->minutes;
    int first = 0, last = r->recording->step_count - 1;
    while (first <= last && from != MCF_NO_TIME && m[first] < from)
        first++;
    while (last >= first && to != MCF_NO_TIME && m[last] > to)
        last--;
    if (first > last)
        return "nothing was measured in that time";
    if (hour_ms < MCF_LEAST_HOUR_MS || hour_ms > MCF_MOST_HOUR_MS)
        return "a measured hour can last from 0.1 seconds to one hour";
    mcf_replay_stop(r);
    for (int i = 0; i < r->path_count; i++) {
        r->paths[i].delay_us = r->paths[i].pipe->settings.delay_us;
        r->paths[i].impaired = r->paths[i].pipe->settings.impaired;
    }
    r->first = first;
    r->last = last;
    r->hour_ms = hour_ms;
    r->since = now;
    r->state = MCF_REPLAY_RUNNING;
    apply(r, first);
    return NULL;
}

void mcf_replay_stop(mcf_replay *r)
{
    if (!is_active(r))
        return;
    for (int i = 0; i < r->path_count; i++) {
        r->paths[i].pipe->settings.delay_us = r->paths[i].delay_us;
        r->paths[i].pipe->settings.impaired |= r->paths[i].impaired; /* something else may need it now */
    }
    r->state = MCF_REPLAY_READY;
}

const char *mcf_replay_pause(mcf_replay *r, int on, int64_t now)
{
    if (r->state != (on ? MCF_REPLAY_RUNNING : MCF_REPLAY_PAUSED))
        return on ? "the replay is not running" : "the replay is not paused";
    if (on)
        r->paused = now;
    else
        r->since += now - r->paused;
    r->state = on ? MCF_REPLAY_PAUSED : MCF_REPLAY_RUNNING;
    return NULL;
}

const char *mcf_replay_jump(mcf_replay *r, int64_t minutes, int64_t now)
{
    if (!is_active(r))
        return "start the replay first";
    const int64_t *m = r->recording->minutes;
    if (minutes < m[r->first] || minutes >= m[r->last] + HOUR)
        return "that is not in the time that is replayed";
    int step = r->last;
    while (m[step] > minutes)
        step--;
    r->since = r->paused = now;
    if (r->state == MCF_REPLAY_DONE)
        r->state = MCF_REPLAY_RUNNING;
    apply(r, step);
    return NULL;
}

int64_t mcf_replay_next(const mcf_replay *r) { return r->state == MCF_REPLAY_RUNNING ? r->since + length(r, r->step) : INT64_MAX; }

void mcf_replay_run(mcf_replay *r, int64_t now)
{
    for (int64_t next; (next = mcf_replay_next(r)) <= now;) {
        r->since = next; /* so that being late does not add up */
        if (r->step == r->last)
            r->state = MCF_REPLAY_DONE;
        else
            apply(r, r->step + 1);
    }
}

mcf_replay_status mcf_replay_now(const mcf_replay *r, int64_t now)
{
    mcf_replay_status s = {.state = r->state};
    if (r->state == MCF_REPLAY_NONE)
        return s;
    const mcf_recording *x = r->recording;
    s.first = x->minutes[0];
    s.last = x->minutes[x->step_count - 1];
    s.from = x->minutes[r->first];
    s.to = x->minutes[r->last];
    s.hour_ms = r->hour_ms;
    s.steps = r->last - r->first + 1;
    s.pairs = r->path_count;
    s.missing = r->missing;
    if (is_active(r)) {
        s.step = r->step - r->first + 1;
        s.minutes = x->minutes[r->step];
        s.since_ms = ((r->state == MCF_REPLAY_PAUSED ? r->paused : now) - r->since) / 1000000;
    }
    return s;
}
