/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/firewall.h"

#include <stdlib.h>
#include <string.h>

#include "network/packet.h"

enum { SETS = 4096, WAYS = 4, PIECES = 64, FIN = 1, SYN = 2, RST = 4, ACK = 16,
       PING = 8, TCP_IDLE_MS = 3600000, IDLE_MS = 120000, CLOSED_MS = 30000, PIECE_MS = 30000,
       REST = -1 /* no rule fits */, OWN = -2 /* the router began it */ };

typedef enum { ANY, INTERNET, SUBNET, NAME } side_kind;
typedef struct { side_kind kind; int count; uint32_t network, mask, addresses[MCF_RULE_ADDRESSES]; } side;
typedef struct { mcf_rule set; side from, to; uint64_t packets; } entry;

/* As in the first packet. A ping goes from its number to PING, and its answer back. */
typedef struct { uint32_t from, to; uint16_t from_port, to_port; uint8_t protocol; } talk;
typedef struct {
    talk t;
    int used, router, rule, fins, closed;
    unsigned version; /* of the rules that it was judged by */
    int64_t last;
} flow;
/* Only the first piece of a split packet has its ports. */
typedef struct { uint32_t from, to, id; int router, used; mcf_verdict verdict; int64_t time; } piece;

struct mcf_firewall {
    mcf_firewall_callbacks callbacks;
    entry rules[MCF_MAX_RULES]; /* in order, those of all routers together */
    int count;
    unsigned version;
    mcf_verdict rest[MCF_MAX_DEVICES];
    uint64_t rest_packets[MCF_MAX_DEVICES];
    flow flows[SETS][WAYS];
    piece pieces[PIECES];
};

/* --- Rules ------------------------------------------------------------------ */

static void look_up(const mcf_firewall *w, const char *name, side *s)
{
    if (!strcmp(name, "any"))
        s->kind = ANY;
    else if (!strcmp(name, "internet"))
        s->kind = INTERNET;
    else if (mcf_read_subnet(name, &s->network, &s->mask))
        s->kind = SUBNET;
    else {
        s->kind = NAME;
        s->count = w->callbacks.find(w->callbacks.context, name, s->addresses);
    }
}

static void prepare(const mcf_firewall *w, entry *e)
{
    look_up(w, e->set.from, &e->from);
    look_up(w, e->set.to, &e->to);
}

void mcf_firewall_refresh(mcf_firewall *w)
{
    for (int i = 0; i < w->count; i++)
        prepare(w, &w->rules[i]);
}

/* Where a router's rule is in the list. The one behind its last is the end of the list, or -1 if there is no such number. */
static int place(const mcf_firewall *w, int router, int at)
{
    int seen = 0;
    for (int i = 0; i < w->count; i++)
        if (w->rules[i].set.router == router && ++seen == at)
            return i;
    return at == seen + 1 ? w->count : -1;
}

static void insert(mcf_firewall *w, int i, entry e)
{
    memmove(&w->rules[i + 1], &w->rules[i], (size_t)(w->count++ - i) * sizeof *w->rules);
    w->rules[i] = e;
    w->version++;
}

static void drop(mcf_firewall *w, int i)
{
    memmove(&w->rules[i], &w->rules[i + 1], (size_t)(--w->count - i) * sizeof *w->rules);
    w->version++;
}

const char *mcf_firewall_add(mcf_firewall *w, const mcf_rule *rule, int at)
{
    entry e = {.set = *rule};
    const int i = at ? place(w, rule->router, at) : w->count;
    if (i < 0)
        return "this router does not have that many rules";
    if (w->count == MCF_MAX_RULES)
        return "there are too many rules";
    prepare(w, &e);
    insert(w, i, e);
    return NULL;
}

static const char *const no_rule = "this router has no rule of that number";

const char *mcf_firewall_change(mcf_firewall *w, const mcf_rule *rule, int at)
{
    const int i = place(w, rule->router, at);
    if (i < 0 || i == w->count)
        return no_rule;
    w->rules[i] = (entry){.set = *rule};
    prepare(w, &w->rules[i]);
    w->version++;
    return NULL;
}

const char *mcf_firewall_remove(mcf_firewall *w, int router, int at)
{
    const int i = place(w, router, at);
    if (i < 0 || i == w->count)
        return no_rule;
    drop(w, i);
    return NULL;
}

const char *mcf_firewall_move(mcf_firewall *w, int router, int from, int to)
{
    const int i = place(w, router, from), k = place(w, router, to);
    if (i < 0 || i == w->count || k < 0 || k == w->count)
        return no_rule;
    const entry e = w->rules[i];
    drop(w, i);
    insert(w, place(w, router, to), e);
    return NULL;
}

void mcf_firewall_otherwise(mcf_firewall *w, int router, mcf_verdict verdict)
{
    w->rest[router] = verdict;
    w->version++;
}

int mcf_firewall_rule(const mcf_firewall *w, int router, int at, mcf_rule_status *out)
{
    const int i = place(w, router, at);
    if (i < 0 || i == w->count)
        return 0;
    *out = (mcf_rule_status){w->rules[i].set, w->rules[i].packets};
    return 1;
}

mcf_verdict mcf_firewall_rest(const mcf_firewall *w, int router, uint64_t *packets)
{
    *packets = w->rest_packets[router];
    return w->rest[router];
}

mcf_firewall *mcf_firewall_new(const mcf_topology *t, const mcf_firewall_callbacks *callbacks)
{
    mcf_firewall *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->callbacks = *callbacks;
    for (int i = 0; i < t->rules.count; i++)
        mcf_firewall_add(w, &t->rules.list[i], 0);
    memcpy(w->rest, t->rules.otherwise, sizeof w->rest);
    return w;
}

void mcf_firewall_free(mcf_firewall *w) { free(w); }

/* --- Packets ---------------------------------------------------------------- */

static int fits(const mcf_firewall *w, const side *s, uint32_t ip)
{
    if (s->kind == SUBNET)
        return !((ip ^ s->network) & s->mask);
    if (s->kind == INTERNET)
        return !w->callbacks.in_lab(w->callbacks.context, ip);
    for (int i = 0; i < s->count && s->kind == NAME; i++)
        if (s->addresses[i] == ip)
            return 1;
    return s->kind == ANY;
}

/* The first rule that fits, or REST. A later piece of a packet has no ports, so rules with ports do not fit it. */
static int first_rule(const mcf_firewall *w, int router, const talk *t, int has_ports)
{
    for (int i = 0; i < w->count; i++) {
        const entry *e = &w->rules[i];
        const mcf_rule *r = &e->set;
        if (r->router == router && (!r->protocol || r->protocol == t->protocol) &&
            (!r->first || (has_ports && t->to_port >= r->first && t->to_port <= r->last)) &&
            fits(w, &e->from, t->from) && fits(w, &e->to, t->to))
            return i;
    }
    return REST;
}

static mcf_verdict verdict_of(const mcf_firewall *w, int router, int rule)
{
    return rule == OWN ? MCF_ALLOW : rule == REST ? w->rest[router] : w->rules[rule].set.verdict;
}

static void count(mcf_firewall *w, int router, int rule)
{
    if (rule == REST)
        w->rest_packets[router]++;
    else if (rule >= 0)
        w->rules[rule].packets++;
}

/* Reads who talks to whom, given an IP packet, of which n bytes are there. */
static talk read_talk(const uint8_t *ip, size_t n)
{
    const size_t header = (size_t)(ip[0] & 15) * 4;
    talk t = {mcf_get32(ip + 12), mcf_get32(ip + 16), 0, 0, ip[9]};
    if (mcf_get16(ip + 6) & 0x1FFF || n < header + 8)
        return t;
    if (t.protocol == MCF_TCP || t.protocol == MCF_UDP) {
        t.from_port = mcf_get16(ip + header);
        t.to_port = mcf_get16(ip + header + 2);
    } else if (t.protocol == MCF_ICMP && (ip[header] == 8 || ip[header] == 0)) {
        const uint16_t number = mcf_get16(ip + header + 4);
        t.from_port = ip[header] ? number : PING;
        t.to_port = ip[header] ? PING : number;
    }
    return t;
}

static flow *set_of(mcf_firewall *w, int router, const talk *t)
{
    /* The same for both directions. */
    uint32_t h = (t->from ^ t->to) * 2654435761u ^ (uint32_t)(t->from_port + t->to_port) * 40503u ^ (uint32_t)t->protocol << 8 ^ (uint32_t)router;
    return w->flows[(h ^ h >> 16) % SETS];
}

static flow *find_flow(mcf_firewall *w, int router, const talk *t, int64_t now)
{
    flow *set = set_of(w, router, t);
    for (int i = 0; i < WAYS; i++) {
        flow *f = &set[i];
        const talk *o = &f->t;
        if (!f->used || f->router != router || o->protocol != t->protocol ||
            !((o->from == t->from && o->to == t->to && o->from_port == t->from_port && o->to_port == t->to_port) ||
              (o->from == t->to && o->to == t->from && o->from_port == t->to_port && o->to_port == t->from_port)))
            continue;
        if (now - f->last < (f->closed ? CLOSED_MS : t->protocol == MCF_TCP ? TCP_IDLE_MS : IDLE_MS))
            return f;
        f->used = 0;
    }
    return NULL;
}

static void remember(mcf_firewall *w, int router, const talk *t, int rule, int64_t now)
{
    flow *set = set_of(w, router, t), *f = set;
    for (int i = 0; i < WAYS && f->used; i++)
        if (!set[i].used || set[i].last < f->last)
            f = &set[i];
    *f = (flow){.t = *t, .used = 1, .router = router, .rule = rule, .version = w->version, .last = now};
}

/* Whether this belongs to something that may still pass. The rules may have changed since it began, and
 * then its first packet is judged again. */
static int passes(mcf_firewall *w, flow *f)
{
    if (f->version != w->version && f->rule != OWN) {
        f->rule = first_rule(w, f->router, &f->t, 1);
        f->version = w->version;
    }
    if (verdict_of(w, f->router, f->rule) == MCF_ALLOW)
        return 1;
    f->used = 0;
    return 0;
}

static mcf_verdict judge(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now)
{
    const uint8_t *ip = p + MCF_ETH;
    const size_t header = (size_t)(ip[0] & 15) * 4, length = n - MCF_ETH;
    const int later = mcf_get16(ip + 6) & 0x1FFF;
    const talk t = read_talk(ip, length);
    const uint8_t *l4 = ip + header;
    if (t.protocol == MCF_ICMP && !later && length >= header + 8 + MCF_IP_HEADER + 8 && (l4[0] == 3 || l4[0] == 11 || l4[0] == 12)) {
        /* An error is about something that was sent, whose beginning it has. */
        const uint8_t *sent = l4 + 8;
        if ((size_t)(sent[0] & 15) * 4 >= MCF_IP_HEADER) {
            const talk about = read_talk(sent, length - header - 8);
            flow *f = find_flow(w, router, &about, now);
            if (f && passes(w, f))
                return MCF_ALLOW;
        }
    }
    if (later) {
        const int rule = first_rule(w, router, &t, 0);
        count(w, router, rule);
        return verdict_of(w, router, rule);
    }
    const int flags = t.protocol == MCF_TCP && length >= header + 14 ? l4[13] : 0;
    flow *f = find_flow(w, router, &t, now);
    if (f && f->closed && (flags & (SYN | ACK)) == SYN) { /* the same ports are used again */
        f->used = 0;
        f = NULL;
    }
    if (f && passes(w, f)) {
        f->last = now;
        if (flags & FIN)
            f->fins |= f->t.from == t.from && f->t.from_port == t.from_port ? 1 : 2;
        f->closed |= f->fins == 3 || flags & RST;
        count(w, router, f->rule);
        return MCF_ALLOW;
    }
    const int rule = first_rule(w, router, &t, 1);
    const mcf_verdict verdict = verdict_of(w, router, rule);
    count(w, router, rule);
    if (verdict == MCF_ALLOW)
        remember(w, router, &t, rule, now);
    return verdict;
}

mcf_verdict mcf_firewall_judge(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now)
{
    const uint32_t bits = mcf_get16(p + 20), from = mcf_get32(p + 26), to = mcf_get32(p + 30), id = (uint32_t)p[23] << 16 | mcf_get16(p + 18);
    if (!(bits & 0x3FFF))
        return judge(w, router, p, n, now);
    piece *x = &w->pieces[(from ^ to ^ id * 31u) % PIECES];
    if (bits & 0x1FFF && x->used && x->router == router && x->from == from && x->to == to && x->id == id && now - x->time < PIECE_MS)
        return x->verdict;
    const mcf_verdict verdict = judge(w, router, p, n, now);
    if (!(bits & 0x1FFF))
        *x = (piece){from, to, id, router, 1, verdict, now};
    return verdict;
}

void mcf_firewall_sent(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now)
{
    const talk t = read_talk(p + MCF_ETH, n - MCF_ETH);
    if (!find_flow(w, router, &t, now))
        remember(w, router, &t, OWN, now);
}
