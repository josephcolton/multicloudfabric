/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/tcp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "network/packet.h"

enum {
    PIECES = 16384, RANGES = 256, SCALE = 10, WINDOW = 16384 /* and so 16 MB */,
    FRAME = MCF_ETH + MCF_IP_HEADER + MCF_TCP_HEADER, FIRST_WINDOW = 10, DUPLICATES = 3,
    MS = 1000000, LEAST_RTO = 200 * MS, ACK_WAIT = 40 * MS, MOMENT = 25 * MS
};
#define FIRST_RTO 1000000000LL
#define MOST_RTO 10000000000LL
#define SINK_IDLE 300000000000LL
#define FASTEST_BPS 1e10 /* a network card of 10 Gbps */
#define UNKNOWN 1e12
#define CUBIC_C 0.4
#define CUBIC_BETA 0.7

/* A segment that was sent and not acknowledged with all before it. */
typedef struct {
    uint64_t at;
    int64_t sent;
    uint16_t length;
    uint8_t flying, sacked, lost, again; /* flying: may still arrive; again: sent more than once */
} piece;

struct mcf_tcp {
    mcf_tcp_kind kind;
    mcf_tcp_state state;
    mcf_tcp_counts *counts;
    unsigned mss;
    uint32_t first, peer_next, reset_at;
    int peer_scale, sack, owe_ack, owe_reset;
    uint64_t total, rate_bps, una, nxt, room; /* room: the window that the other end allows */

    piece *pieces; /* a ring; their numbers go on and on */
    uint64_t oldest, newest; /* the first number, and the one after the last */
    int flying, lost, again; /* how many are; again: of those that are flying */
    int ghosts;              /* without SACK, those that duplicates tell of */
    uint64_t top[DUPLICATES]; /* the highest numbers that were sacked, plus one */
    uint64_t scanned, resend; /* no piece before these is newly lost, or waits to be sent again */

    double window, threshold;
    uint64_t recover; /* one loss of this data was answered already */
    int recovering, duplicates, limited;
    int64_t rtt, rtt_change, rto, timer, tries_since;
    int64_t line_free, next_new; /* when the card is ready, and when 'rate' allows new data */
    double top_window, prior, origin, k, friendly; /* CUBIC; prior: the window before it was lowered last */
    int64_t epoch;

    mcf_tcp_moment moments[MCF_TCP_MOMENTS];
    int moment_count, moment_next;
};

static piece *at(const mcf_tcp *t, uint64_t number) { return &t->pieces[number % PIECES]; }

static void remember(mcf_tcp *t, int64_t now, int always)
{
    const int last = (t->moment_next + MCF_TCP_MOMENTS - 1) % MCF_TCP_MOMENTS;
    if (!always && t->moment_count && now - t->moments[last].time < MOMENT)
        return;
    t->moments[t->moment_next] = mcf_tcp_now(t, now);
    t->moment_next = (t->moment_next + 1) % MCF_TCP_MOMENTS;
    if (t->moment_count < MCF_TCP_MOMENTS)
        t->moment_count++;
}

mcf_tcp_moment mcf_tcp_now(const mcf_tcp *t, int64_t now)
{
    return (mcf_tcp_moment){now, (float)t->window, t->threshold >= UNKNOWN ? -1 : (float)t->threshold, (float)t->rtt / MS};
}

int mcf_tcp_past(const mcf_tcp *t, int64_t since, mcf_tcp_moment *out, int most)
{
    int n = 0;
    for (int i = t->moment_count; i > 0 && n < most; i--) {
        const mcf_tcp_moment *m = &t->moments[(t->moment_next + MCF_TCP_MOMENTS - i) % MCF_TCP_MOMENTS];
        if (m->time > since)
            out[n++] = *m;
    }
    return n;
}

mcf_tcp *mcf_tcp_new(mcf_tcp_kind kind, unsigned mss, uint64_t total, uint64_t rate_bps, uint32_t first,
                     mcf_tcp_counts *counts, int64_t now)
{
    mcf_tcp *t = calloc(1, sizeof *t);
    if (!t || !(t->pieces = calloc(PIECES, sizeof *t->pieces))) {
        free(t);
        return NULL;
    }
    t->kind = kind;
    t->mss = mss;
    t->total = total;
    t->rate_bps = rate_bps;
    t->first = first;
    t->counts = counts;
    t->window = kind == MCF_TAHOE ? 1 : FIRST_WINDOW;
    t->threshold = UNKNOWN;
    t->rto = FIRST_RTO;
    t->timer = now; /* the first SYN */
    t->tries_since = 0;
    return t;
}

void mcf_tcp_free(mcf_tcp *t)
{
    if (t)
        free(t->pieces);
    free(t);
}

mcf_tcp_state mcf_tcp_state_of(const mcf_tcp *t) { return t->state; }

const char *mcf_tcp_phase(const mcf_tcp *t)
{
    return t->state == MCF_TCP_OPENING ? "connecting" : t->state != MCF_TCP_OPEN ? "closed" :
           t->recovering ? "recovery" : t->window < t->threshold ? "slow start" : "congestion avoidance";
}

int mcf_tcp_abort(const mcf_tcp *t, mcf_segment *out)
{
    *out = (mcf_segment){.seq = t->first + 1 + (uint32_t)t->nxt, .ack = t->peer_next, .flags = MCF_RST | MCF_ACK};
    return t->state == MCF_TCP_OPEN || t->state == MCF_TCP_FINISHING;
}

void mcf_tcp_change(mcf_tcp *t, uint64_t total, uint64_t rate_bps)
{
    t->total = total;
    t->rate_bps = rate_bps;
    t->next_new = 0;
}

/* Everything that is not acknowledged is to be sent again. */
static void lose_all(mcf_tcp *t)
{
    for (uint64_t i = t->oldest; i < t->newest; i++) {
        piece *p = at(t, i);
        p->flying = 0;
        p->lost = !p->sacked;
    }
    t->flying = t->again = t->ghosts = t->lost = 0;
    for (uint64_t i = t->oldest; i < t->newest; i++)
        t->lost += at(t, i)->lost;
    t->resend = t->oldest;
    t->scanned = t->newest;
}

void mcf_tcp_shrink(mcf_tcp *t, unsigned mss)
{
    if (mss >= t->mss || mss < 1)
        return;
    t->mss = mss;
    /* The pieces are too large, so all of them are forgotten and cut anew. */
    t->nxt = t->una;
    t->oldest = t->newest;
    t->flying = t->again = t->ghosts = t->lost = 0;
    memset(t->top, 0, sizeof t->top);
    t->timer = t->state == MCF_TCP_OPENING ? t->timer : 0;
    t->recovering = 0;
}

/* --- Congestion control ----------------------------------------------------------- */

/* A loss was seen, or for the first time a timeout. */
static void lower(mcf_tcp *t)
{
    const double beta = t->kind == MCF_CUBIC ? CUBIC_BETA : 0.5;
    if (t->kind == MCF_CUBIC) /* leave room for others if it had not got back to where it was */
        t->top_window = t->window < t->top_window ? t->window * (1 + CUBIC_BETA) / 2 : t->window;
    t->prior = t->window;
    t->epoch = 0;
    t->threshold = fmax(t->window * beta, 2);
}

/* So many packets have arrived. */
static void raise_window(mcf_tcp *t, int packets, int64_t now)
{
    if (t->kind == MCF_TAHOE && packets > 1)
        packets = 1; /* once for each acknowledgment, as it was then */
    else if (!t->sack && packets > 2)
        packets = 2;
    if (t->window < t->threshold) {
        t->window = fmin(t->window + packets, fmax(t->threshold, t->window));
    } else if (t->kind != MCF_CUBIC) {
        t->window += packets / t->window;
    } else {
        if (!t->epoch) {
            t->epoch = now;
            t->k = t->window < t->top_window ? cbrt((t->top_window - t->window) / CUBIC_C) : 0;
            t->origin = fmax(t->window, t->top_window);
            t->friendly = t->window;
        }
        const double s = (double)(now - t->epoch + t->rtt) / 1e9 - t->k;
        const double target = fmin(t->origin + CUBIC_C * s * s * s, t->window * 1.5);
        /* As fast as Reno would be, where the cubic curve is slower than that. */
        t->friendly += (t->friendly < t->prior ? 3 * (1 - CUBIC_BETA) / (1 + CUBIC_BETA) : 1) * packets / t->window;
        if (target > t->window)
            t->window += packets * (target - t->window) / t->window;
        t->window = fmax(t->window, t->friendly);
    }
    t->window = fmin(t->window, PIECES);
}

/* --- Sending -------------------------------------------------------------------------- */

static int64_t span(size_t frame, double bps) { return (int64_t)((double)frame * 8e9 / bps); }

/* The length of the next new piece, or 0 if there is none to send now. */
static size_t new_length(const mcf_tcp *t)
{
    const uint64_t used = t->nxt - t->una;
    size_t n = t->mss;
    if (t->newest - t->oldest >= PIECES || (t->total && t->nxt >= t->total))
        return 0;
    if (t->total && t->total - t->nxt < n)
        n = (size_t)(t->total - t->nxt);
    if (used + n <= t->room)
        return n;
    return !used ? (size_t)t->room : 0; /* less than a full one only if nothing else is on the way */
}

static int has_room(const mcf_tcp *t) { return t->flying - t->ghosts < (int)t->window; }

static int all_arrived(const mcf_tcp *t) { return t->total && t->una >= t->total; }

int64_t mcf_tcp_next(const mcf_tcp *t)
{
    if (t->owe_ack || t->owe_reset)
        return 0;
    if (t->state == MCF_TCP_OPENING || t->state == MCF_TCP_FINISHING)
        return t->timer;
    if (t->state != MCF_TCP_OPEN)
        return INT64_MAX;
    int64_t next = t->timer ? t->timer : INT64_MAX;
    if (all_arrived(t))
        next = 0;
    else if (has_room(t) && (t->lost || new_length(t))) {
        const int64_t when = t->lost ? t->line_free : t->line_free > t->next_new ? t->line_free : t->next_new;
        next = when < next ? when : next;
    }
    return next;
}

static void time_out(mcf_tcp *t, int64_t now)
{
    t->counts->timeouts++;
    if (t->una >= t->recover || !t->threshold)
        lower(t);
    t->window = 1;
    t->recovering = t->duplicates = 0;
    t->recover = t->nxt;
    t->rto = t->rto * 2 < MOST_RTO ? t->rto * 2 : MOST_RTO;
    t->timer = 0;
    lose_all(t);
    remember(t, now, 1);
}

static void put_options(mcf_tcp *t, mcf_segment *out)
{
    uint8_t *o = out->options;
    o[0] = 2, o[1] = 4;
    mcf_put16(o + 2, t->mss);
    o[4] = 1, o[5] = 3, o[6] = 3, o[7] = SCALE;
    out->option_bytes = 8;
    if (t->kind != MCF_TAHOE) {
        o[8] = o[9] = 1, o[10] = 4, o[11] = 2; /* selective acknowledgments, please */
        out->option_bytes = 12;
    }
}

int mcf_tcp_run(mcf_tcp *t, int64_t now, mcf_segment *out)
{
    *out = (mcf_segment){.seq = t->first + 1 + (uint32_t)t->nxt, .ack = t->peer_next, .window = WINDOW, .flags = MCF_ACK};
    if (t->owe_reset) {
        t->owe_reset = 0;
        *out = (mcf_segment){.seq = t->reset_at, .flags = MCF_RST};
        return 1;
    }
    if (t->state == MCF_TCP_OPENING) {
        if (now < t->timer)
            return 0;
        t->tries_since = t->tries_since ? -1 : now; /* -1: sent again, so its answer tells no time */
        t->timer = now + t->rto;
        t->rto = t->rto * 2 < MOST_RTO ? t->rto * 2 : MOST_RTO;
        *out = (mcf_segment){.seq = t->first, .window = WINDOW, .flags = MCF_SYN};
        put_options(t, out);
        return 1;
    }
    if (t->owe_ack) {
        t->owe_ack = 0;
        return 1;
    }
    if (t->state == MCF_TCP_FINISHING || (t->state == MCF_TCP_OPEN && all_arrived(t))) {
        if (t->state == MCF_TCP_OPEN) {
            t->state = MCF_TCP_FINISHING;
            t->tries_since = 0;
        } else if (now < t->timer) {
            return 0;
        }
        if (++t->tries_since > 5) { /* the other end is gone */
            t->state = MCF_TCP_FINISHED;
            return 0;
        }
        t->timer = now + t->rto;
        out->flags |= MCF_FIN;
        out->seq = t->first + 1 + (uint32_t)t->total;
        return 1;
    }
    if (t->state != MCF_TCP_OPEN)
        return 0;
    int probe = 0;
    if (t->timer && now >= t->timer) {
        probe = t->oldest == t->newest;
        if (probe)
            t->timer = 0;
        else
            time_out(t, now);
    }
    t->limited = !has_room(t);
    if ((t->limited && !probe) || now < t->line_free)
        return 0;
    piece *p = NULL;
    if (t->lost) {
        while (t->resend < t->oldest || !at(t, t->resend)->lost)
            t->resend++;
        p = at(t, t->resend);
        p->lost = 0;
        p->again = 1;
        t->lost--;
        t->again++;
        t->counts->resent++;
    } else {
        size_t n = new_length(t);
        if (!n && probe && (!t->total || t->nxt < t->total))
            n = 1; /* has the other end got room again? */
        if (!n || (now < t->next_new && !probe))
            return 0;
        p = at(t, t->newest++);
        *p = (piece){.at = t->nxt, .length = (uint16_t)n};
        t->nxt += n;
        if (t->rate_bps) { /* it may catch up a little */
            if (t->next_new < now - 100 * MS)
                t->next_new = now - 100 * MS;
            t->next_new += span(FRAME + n, (double)t->rate_bps);
        }
    }
    p->flying = 1;
    p->sent = now;
    t->flying++;
    t->limited = !has_room(t);
    t->counts->sent++;
    t->counts->sent_bytes += FRAME + p->length;
    t->line_free = now + span(FRAME + p->length, FASTEST_BPS);
    if (!t->timer)
        t->timer = now + t->rto;
    out->seq = t->first + 1 + (uint32_t)p->at;
    out->data = p->length;
    remember(t, now, 0);
    return 1;
}

/* --- Hearing ------------------------------------------------------------------------- */

/* Finds an option of a header, or returns NULL. */
static const uint8_t *option(const uint8_t *tcp, size_t header, int kind, int length)
{
    for (size_t i = MCF_TCP_HEADER; i < header && tcp[i];) {
        if (tcp[i] == 1) {
            i++;
            continue;
        }
        if (i + 1 >= header || tcp[i + 1] < 2 || i + tcp[i + 1] > header)
            return NULL;
        if (tcp[i] == kind && (!length || tcp[i + 1] == length))
            return tcp + i;
        i += tcp[i + 1];
    }
    return NULL;
}

static void set_rto(mcf_tcp *t)
{
    t->rto = t->rtt + (4 * t->rtt_change > LEAST_RTO ? 4 * t->rtt_change : LEAST_RTO);
    if (t->rto > MOST_RTO)
        t->rto = MOST_RTO;
}

static void measure(mcf_tcp *t, int64_t rtt)
{
    if (rtt < 0)
        return;
    if (!t->rtt) {
        t->rtt = rtt > 0 ? rtt : 1;
        t->rtt_change = rtt / 2;
    } else {
        const int64_t off = rtt > t->rtt ? rtt - t->rtt : t->rtt - rtt;
        t->rtt_change += (off - t->rtt_change) / 4;
        t->rtt += (rtt - t->rtt) / 8;
    }
    set_rto(t);
}

/* It has arrived. */
static void land(mcf_tcp *t, piece *p)
{
    if (p->flying) {
        t->flying--;
        t->again -= p->again;
    }
    t->lost -= p->lost;
    p->flying = p->lost = 0;
}

static void mark_lost(mcf_tcp *t, uint64_t number)
{
    piece *p = at(t, number);
    if (!p->flying || p->sacked)
        return;
    land(t, p);
    p->lost = 1;
    t->lost++;
    if (number < t->resend)
        t->resend = number;
}

/* The numbers of the pieces that begin at or after this. They are in order. */
static uint64_t find_piece(const mcf_tcp *t, uint64_t data)
{
    uint64_t low = t->oldest, high = t->newest;
    while (low < high) {
        const uint64_t middle = low + (high - low) / 2;
        if (at(t, middle)->at < data)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

/* Takes note of selective acknowledgments. Returns how many pieces they tell of for the first time. */
static int take_sacks(mcf_tcp *t, const uint8_t *tcp, size_t header, int64_t now, int64_t *rtt, int64_t *latest)
{
    const uint8_t *o = option(tcp, header, 5, 0);
    int fresh = 0;
    for (int b = 0; o && 2 + (b + 1) * 8 <= o[1]; b++) {
        const uint32_t base = t->first + 1 + (uint32_t)t->una;
        const int32_t from = (int32_t)(mcf_get32(o + 2 + b * 8) - base), to = (int32_t)(mcf_get32(o + 6 + b * 8) - base);
        if (from < 0 || to <= from || t->una + (uint64_t)to > t->nxt)
            continue;
        for (uint64_t i = find_piece(t, t->una + (uint64_t)from); i < t->newest; i++) {
            piece *p = at(t, i);
            if (p->at + p->length > t->una + (uint64_t)to)
                break;
            if (p->sacked)
                continue;
            if (p->flying && !p->again)
                *rtt = now - p->sent;
            if (p->flying && p->sent > *latest)
                *latest = p->sent;
            land(t, p);
            p->sacked = 1;
            fresh++;
            /* Keep the highest few. */
            for (uint64_t n = i + 1, k = 0; k < DUPLICATES; k++)
                if (n > t->top[k]) {
                    const uint64_t down = t->top[k];
                    t->top[k] = n;
                    n = down;
                }
        }
    }
    return fresh;
}

static void see_losses(mcf_tcp *t, int64_t latest, int advanced, int64_t now)
{
    if (t->sack) {
        /* Three later ones have arrived. */
        const uint64_t limit = t->top[DUPLICATES - 1] ? t->top[DUPLICATES - 1] - 1 : 0;
        for (uint64_t i = t->scanned > t->oldest ? t->scanned : t->oldest; i < limit; i++)
            if (!at(t, i)->again)
                mark_lost(t, i);
        if (limit > t->scanned)
            t->scanned = limit;
        /* Something that was sent after it was sent again has arrived. Links keep the order. */
        for (uint64_t i = t->oldest; t->again && i < t->newest && at(t, i)->at < t->recover; i++)
            if (at(t, i)->again && at(t, i)->flying && at(t, i)->sent < latest)
                mark_lost(t, i);
    } else if (t->oldest < t->newest && t->una >= t->recover && t->duplicates == DUPLICATES) {
        mark_lost(t, t->oldest);
    } else if (t->oldest < t->newest && t->recovering && advanced && t->una < t->recover) {
        mark_lost(t, t->oldest); /* the next hole */
    }
    if (!t->lost || t->recovering || t->una < t->recover)
        return;
    lower(t);
    t->recover = t->nxt;
    if (t->kind == MCF_TAHOE) {
        t->window = 1;
        t->duplicates = 0;
        lose_all(t);
    } else {
        t->window = t->threshold;
        t->recovering = 1;
        t->ghosts = t->sack ? 0 : t->flying < DUPLICATES ? t->flying : DUPLICATES;
    }
    remember(t, now, 1);
}

static void take_ack(mcf_tcp *t, uint64_t to, const uint8_t *tcp, size_t header, int only, int64_t now)
{
    int arrived = 0;
    int64_t rtt = -1, latest = 0;
    const int busy = t->limited || t->flying * 2 > (int)t->window, advanced = to > t->una;
    while (t->oldest < t->newest && at(t, t->oldest)->at + at(t, t->oldest)->length <= to) {
        piece *p = at(t, t->oldest++);
        if (p->flying && !p->again)
            rtt = now - p->sent;
        if (p->flying && p->sent > latest)
            latest = p->sent;
        arrived += !p->sacked;
        land(t, p);
        t->counts->arrived++;
        t->counts->arrived_bytes += FRAME + p->length;
        t->counts->delay_us += (uint64_t)(t->rtt > 0 ? t->rtt : rtt > 0 ? rtt : 0) / 1000;
    }
    if (t->oldest < t->newest && at(t, t->oldest)->at < to) { /* a part of one */
        piece *p = at(t, t->oldest);
        p->length = (uint16_t)(p->at + p->length - to);
        p->at = to;
    }
    t->counts->data += to - t->una;
    t->una = to;
    if (t->sack)
        arrived += take_sacks(t, tcp, header, now, &rtt, &latest);
    measure(t, rtt);
    if (advanced) {
        if (t->rtt)
            set_rto(t); /* it gets through again, so there is no more need to wait longer */
        t->duplicates = 0;
        t->ghosts = t->recovering && t->ghosts > arrived ? t->ghosts - arrived : 0;
        t->timer = t->oldest < t->newest ? now + t->rto : 0;
    } else if (only && !t->sack && t->oldest < t->newest) {
        t->duplicates++;
        if (t->recovering && t->ghosts < t->flying)
            t->ghosts++;
    }
    if (!t->room && !t->timer) /* ask again later */
        t->timer = now + t->rto;
    see_losses(t, latest, advanced, now);
    if (t->recovering && t->una >= t->recover) {
        t->recovering = t->ghosts = 0;
        remember(t, now, 1);
    } else if (!t->recovering && arrived && busy) {
        raise_window(t, arrived, now);
    }
    remember(t, now, 0);
}

void mcf_tcp_hear(mcf_tcp *t, const uint8_t *tcp, size_t header, size_t data, int64_t now)
{
    const uint32_t seq = mcf_get32(tcp + 4), ack = mcf_get32(tcp + 8);
    const int flags = tcp[13];
    if (t->state == MCF_TCP_OPENING) {
        if (!(flags & MCF_ACK))
            return;
        if (ack != t->first + 1) { /* it remembers a connection from before */
            if (!(flags & MCF_RST)) {
                t->owe_reset = 1;
                t->reset_at = ack;
                t->timer = now + 10 * MS;
            }
            return;
        }
        if (flags & MCF_RST)
            t->state = MCF_TCP_BROKEN;
        if (flags & MCF_RST || !(flags & MCF_SYN))
            return;
        const uint8_t *size = option(tcp, header, 2, 4), *scale = option(tcp, header, 3, 3);
        if (size && mcf_get16(size + 2) >= 48 && mcf_get16(size + 2) < t->mss)
            t->mss = mcf_get16(size + 2);
        t->peer_scale = scale ? scale[2] > 14 ? 14 : scale[2] : 0;
        t->sack = t->kind != MCF_TAHOE && option(tcp, header, 4, 2);
        t->room = mcf_get16(tcp + 14);
        t->peer_next = seq + 1;
        t->owe_ack = 1;
        t->state = MCF_TCP_OPEN;
        t->timer = 0;
        t->rto = FIRST_RTO;
        if (t->tries_since > 0)
            measure(t, now - t->tries_since);
        remember(t, now, 1);
        return;
    }
    if (flags & MCF_RST) {
        if (seq == t->peer_next)
            t->state = t->state == MCF_TCP_FINISHING ? MCF_TCP_FINISHED : MCF_TCP_BROKEN;
        return;
    }
    /* What it says is not used, but it must not say it again. */
    if (data || flags & (MCF_FIN | MCF_SYN)) {
        if (seq == t->peer_next)
            t->peer_next += (uint32_t)data + !!(flags & MCF_FIN);
        t->owe_ack = 1;
    }
    if (!(flags & MCF_ACK) || t->state == MCF_TCP_FINISHED || t->state == MCF_TCP_BROKEN)
        return;
    const int32_t more = (int32_t)(ack - (t->first + 1 + (uint32_t)t->una));
    if (t->state == MCF_TCP_FINISHING) {
        if (more == 1)
            t->state = MCF_TCP_FINISHED;
        return;
    }
    if (more < 0 || t->una + (uint64_t)more > t->nxt)
        return;
    const uint64_t room = (uint64_t)mcf_get16(tcp + 14) << t->peer_scale;
    const int same = room == t->room;
    t->room = room;
    take_ack(t, t->una + (uint64_t)more, tcp, header, !data && same && !(flags & MCF_FIN), now);
}

/* --- The other end ----------------------------------------------------------------------- */

struct mcf_tcp_sink {
    uint32_t first, next; /* its own first number, and the next that it expects */
    unsigned mss;
    int open, sack, scale, finished, waiting; /* waiting: segments that were not acknowledged yet */
    int64_t timer, heard;
    struct { uint32_t from, to; } ranges[RANGES]; /* beyond a hole, in order */
    int count, latest; /* latest: the one that changed last */
};

mcf_tcp_sink *mcf_tcp_sink_new(unsigned mss, uint32_t first)
{
    mcf_tcp_sink *k = calloc(1, sizeof *k);
    if (k) {
        k->mss = mss;
        k->first = first;
    }
    return k;
}

void mcf_tcp_sink_free(mcf_tcp_sink *k) { free(k); }

int64_t mcf_tcp_sink_next(const mcf_tcp_sink *k) { return k->waiting ? k->timer : INT64_MAX; }

int mcf_tcp_sink_done(const mcf_tcp_sink *k, int64_t now)
{
    return k->finished > 1 || now - k->heard > (k->finished ? FIRST_RTO * 10 : SINK_IDLE);
}

int mcf_tcp_sink_run(mcf_tcp_sink *k, mcf_segment *out)
{
    *out = (mcf_segment){.seq = k->first + 1, .ack = k->next, .window = WINDOW, .flags = MCF_ACK};
    if (!k->scale)
        out->window = 65535;
    k->waiting = 0;
    if (k->finished)
        out->flags |= MCF_FIN;
    if (k->sack && k->count) {
        const int most = k->count < 4 ? k->count : 4;
        uint8_t *o = out->options;
        o[0] = o[1] = 1, o[2] = 5, o[3] = (uint8_t)(2 + 8 * most);
        for (int b = 0, i = k->latest; b < most; b++, i = (i + 1) % k->count) {
            mcf_put32(o + 4 + b * 8, k->ranges[i].from);
            mcf_put32(o + 8 + b * 8, k->ranges[i].to);
        }
        out->option_bytes = 4 + 8 * (size_t)most;
    }
    return 1;
}

static int before(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }

/* Keeps what came after a hole. */
static void keep(mcf_tcp_sink *k, uint32_t from, uint32_t to)
{
    int i = 0, end;
    while (i < k->count && before(k->ranges[i].to, from))
        i++;
    for (end = i; end < k->count && !before(to, k->ranges[end].from); end++) { /* these touch it */
        if (before(k->ranges[end].from, from))
            from = k->ranges[end].from;
        if (before(to, k->ranges[end].to))
            to = k->ranges[end].to;
    }
    if (end == i && k->count == RANGES)
        return; /* it has to be sent again */
    memmove(&k->ranges[i + 1], &k->ranges[end], (size_t)(k->count - end) * sizeof *k->ranges);
    k->count += 1 - (end - i);
    k->ranges[i].from = from;
    k->ranges[i].to = to;
    k->latest = i;
}

int mcf_tcp_sink_hear(mcf_tcp_sink *k, const uint8_t *tcp, size_t header, size_t data, int64_t now, mcf_segment *out)
{
    const uint32_t seq = mcf_get32(tcp + 4);
    const int flags = tcp[13];
    k->heard = now;
    if (flags & MCF_RST) {
        k->finished = 2;
        return 0;
    }
    if (flags & MCF_SYN) {
        uint8_t *o = out->options;
        k->next = seq + 1;
        k->open = 1;
        k->count = k->waiting = k->finished = 0;
        k->scale = option(tcp, header, 3, 3) != NULL;
        k->sack = option(tcp, header, 4, 2) != NULL;
        *out = (mcf_segment){.seq = k->first, .ack = k->next, .window = WINDOW, .flags = MCF_SYN | MCF_ACK, .option_bytes = 4};
        o[0] = 2, o[1] = 4;
        mcf_put16(o + 2, k->mss);
        if (k->scale) {
            o[4] = 1, o[5] = 3, o[6] = 3, o[7] = SCALE;
            out->option_bytes = 8;
        }
        if (k->sack) {
            o = out->options + out->option_bytes;
            o[0] = o[1] = 1, o[2] = 4, o[3] = 2;
            out->option_bytes += 4;
        }
        return 1;
    }
    if (!k->open)
        return 0;
    if (k->finished && flags & MCF_ACK && mcf_get32(tcp + 8) == k->first + 2) {
        k->finished = 2; /* both ends are done */
        return 0;
    }
    const uint32_t end = seq + (uint32_t)data;
    int now_ack = 0;
    if (data) {
        const int hole = k->count > 0;
        if (before(k->next, seq)) {
            keep(k, seq, end);
            now_ack = 1;
        } else if (!before(k->next, end)) {
            now_ack = 1; /* it has that already */
        } else {
            k->next = end;
            int gone = 0;
            while (gone < k->count && !before(k->next, k->ranges[gone].from)) {
                if (before(k->next, k->ranges[gone].to))
                    k->next = k->ranges[gone].to;
                gone++;
            }
            memmove(k->ranges, k->ranges + gone, (size_t)(k->count - gone) * sizeof *k->ranges);
            k->count -= gone;
            k->latest = 0;
            now_ack = hole || k->waiting;
        }
        if (!k->waiting)
            k->timer = now + ACK_WAIT; /* every second one is acknowledged at once */
        k->waiting++;
    }
    if (flags & MCF_FIN) {
        if (end == k->next && !k->finished) {
            k->next++;
            k->finished = 1;
        }
        now_ack = 1;
    }
    return now_ack ? mcf_tcp_sink_run(k, out) : 0;
}
