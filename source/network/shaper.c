/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/shaper.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "network/packet.h"

enum { MIN_QUEUE_BYTES = 32 * 1514, MAX_IN_FLIGHT = 64 << 20 };

void mcf_shaper_init(mcf_shaper *s, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    s->random = seed ? seed : 1;
}

void mcf_shaper_free(mcf_shaper *s)
{
    for (size_t i = 0; i < s->count; i++)
        free(s->heap[i]);
    free(s->heap);
    memset(s, 0, sizeof *s);
}

/* xorshift64*, giving a number from 0 up to but not including 1 */
static double chance(mcf_shaper *s)
{
    s->random ^= s->random >> 12;
    s->random ^= s->random << 25;
    s->random ^= s->random >> 27;
    return (double)((s->random * 0x2545F4914F6CDD1Du) >> 11) / 9007199254740992.0;
}

static int before(const mcf_shaped_frame *a, const mcf_shaped_frame *b)
{
    return a->due != b->due ? a->due < b->due : a->order < b->order;
}

static int64_t send_time(const mcf_link_settings *s, size_t bytes)
{
    return (int64_t)((double)bytes * 8e9 / (double)s->bandwidth_bps + 0.5);
}

/* How much the jitter adds to the delay of a frame sent at 'at', in nanoseconds.
 * The delay grows or shrinks by half of the time that passes, and turns at its
 * limits and at random moments between them. That makes all delays as likely. */
static int64_t jitter(mcf_shaper *s, mcf_pipe *p, int64_t at)
{
    const double most = (double)p->settings.jitter_us * 1000, speed = 0.5;
    double left = at > p->jitter_at ? (double)(at - p->jitter_at) : 0;
    if (!p->jitter_way || left >= 2 * most) {
        /* After so long, no delay can put this frame before the last one. */
        p->jitter = chance(s) * 2 - 1;
        p->jitter_way = chance(s) < 0.5 ? -1 : 1;
        left = 0;
    }
    left *= speed / most; /* now how far it moves, of the 2 from one limit to the other */
    while (left > 0) {
        const double turn = -2 * log(1 - chance(s)), limit = 1 - p->jitter * p->jitter_way;
        double step = turn < limit ? turn : limit;
        const int turns = step <= left;
        step = turns ? step : left;
        p->jitter += step * p->jitter_way;
        left -= step;
        if (turns)
            p->jitter_way = -p->jitter_way;
    }
    p->jitter_at = at > p->jitter_at ? at : p->jitter_at;
    return (int64_t)(p->jitter * most);
}

int mcf_shaper_push(mcf_shaper *s, mcf_pipe *p, int target, const uint8_t *frame, size_t length,
                    int64_t now)
{
    const mcf_link_settings *set = &p->settings;
    /* Nobody is told about a frame that is too big. Routers check before this. */
    if (p->down || length > MCF_ETH + mcf_tag_size(frame, length) + mcf_settings_mtu(set)) {
        p->dropped++;
        return 0;
    }
    if (set->loss > 0 && chance(s) < set->loss) {
        p->lost++;
        return 0;
    }
    if (!set->impaired && !p->frames) {
        p->passed++;
        p->bytes += length;
        return 1;
    }
    int64_t sent = now;
    if (set->bandwidth_bps) {
        int64_t start = p->free_at > now ? p->free_at : now, limit = (int64_t)set->queue_us * 1000;
        if (!limit) {
            limit = send_time(set, MIN_QUEUE_BYTES);
            limit = limit > MCF_QUEUE_NS ? limit : MCF_QUEUE_NS;
        }
        if (start - now > limit) {
            p->dropped++;
            return 0;
        }
        sent = start + send_time(set, length);
    }
    int64_t delay = (int64_t)set->delay_us * 1000;
    if (set->jitter_us)
        delay += jitter(s, p, sent);
    int64_t due = sent + (delay > 0 ? delay : 0);
    if (due < p->last_due) /* the settings were changed */
        due = p->last_due;

    if (s->count == s->limit) {
        size_t limit = s->limit ? s->limit * 2 : 256;
        mcf_shaped_frame **heap = realloc(s->heap, limit * sizeof *heap);
        if (heap) {
            s->heap = heap;
            s->limit = limit;
        }
    }
    mcf_shaped_frame *f = s->count < s->limit && p->in_flight + length <= MAX_IN_FLIGHT
                              ? malloc(sizeof *f + length) : NULL;
    if (!f) {
        p->dropped++;
        return 0;
    }
    if (set->bandwidth_bps)
        p->free_at = sent;
    p->last_due = due;
    p->in_flight += length;
    p->frames++;
    f->due = due;
    f->since = now;
    f->order = s->order++;
    f->pipe = p;
    f->target = target;
    f->length = length;
    memcpy(f->data, frame, length);
    size_t i = s->count++;
    for (; i && before(f, s->heap[(i - 1) / 2]); i = (i - 1) / 2)
        s->heap[i] = s->heap[(i - 1) / 2];
    s->heap[i] = f;
    return 0;
}

int64_t mcf_shaper_next(const mcf_shaper *s) { return s->count ? s->heap[0]->due : INT64_MAX; }

mcf_shaped_frame *mcf_shaper_pop(mcf_shaper *s, int64_t now)
{
    while (s->count && s->heap[0]->due <= now) {
        mcf_shaped_frame *f = s->heap[0], *last = s->heap[--s->count];
        size_t i = 0;
        for (size_t c; (c = 2 * i + 1) < s->count; i = c) {
            if (c + 1 < s->count && before(s->heap[c + 1], s->heap[c]))
                c++;
            if (!before(s->heap[c], last))
                break;
            s->heap[i] = s->heap[c];
        }
        if (s->count)
            s->heap[i] = last;
        f->pipe->in_flight -= f->length;
        f->pipe->frames--;
        if (!f->pipe->down) {
            f->pipe->passed++;
            f->pipe->bytes += f->length;
            f->pipe->delayed_us += (uint64_t)((f->due - f->since) / 1000);
            return f;
        }
        f->pipe->dropped++; /* the link was cut while the frame was on its way */
        free(f);
    }
    return NULL;
}
