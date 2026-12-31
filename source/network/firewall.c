/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/firewall.h"

#include <stdlib.h>
#include <string.h>

#include "network/ipv6.h"
#include "network/packet.h"

enum { SETS = 4096, WAYS = 4, PIECES = 64, FIN = 1, SYN = 2, RST = 4, ACK = 16,
       PING = 8, TCP_IDLE_MS = 3600000, IDLE_MS = 120000, CLOSED_MS = 30000, PIECE_MS = 30000,
       REST = -1 /* no rule fits */, OWN = -2 /* the router began it */ };

typedef enum { ANY, INTERNET, SUBNET, NAME } side_kind;
/* One table holds the addresses of both kinds, with those of IPv4 as in mcf_ip6_from_ip(). */
typedef struct { side_kind kind; int count, six, bits; mcf_ip6 network, addresses[MCF_RULE_ADDRESSES]; } side;
typedef struct { mcf_rule set; side from, to; uint64_t packets; } entry;

/* As in the first packet. A ping goes from its number to PING, and its answer back. */
typedef struct { mcf_ip6 from, to; uint16_t from_port, to_port; uint8_t protocol, six; } talk;
typedef struct {
    talk t;
    int used, router, rule, fins, closed;
    unsigned version; /* of the rules that it was judged by */
    int64_t last;
} flow;
/* What a packet says. */
typedef struct {
    talk t;
    const uint8_t *l4; /* the header behind that of IP, of which 'rest' bytes are there */
    size_t rest;
    int split, later; /* it is a piece of a packet, and not the first */
    int unclear;      /* its ports cannot be found, although it should have some */
    uint32_t id;      /* the same for all pieces */
} packet;
/* Only the first piece of a split packet has its ports. */
typedef struct { mcf_ip6 from, to; uint32_t id; int router, used; mcf_verdict verdict; int64_t time; } piece;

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
    uint32_t network, mask;
    if (!strcmp(name, "any"))
        s->kind = ANY;
    else if (!strcmp(name, "internet"))
        s->kind = INTERNET;
    else if (mcf_read_subnet6(name, &s->network, &s->bits)) {
        s->kind = SUBNET;
        s->six = 1;
    } else if (mcf_read_subnet(name, &network, &mask)) {
        s->kind = SUBNET;
        s->network = mcf_ip6_from_ip(network);
        for (s->bits = 96; mask; mask <<= 1)
            s->bits++;
    } else {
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

static int fits(const mcf_firewall *w, const side *s, const mcf_ip6 *ip, int six)
{
    if (s->kind == SUBNET)
        return s->six == six && mcf_ip6_near(ip, &s->network, s->bits);
    if (s->kind == INTERNET)
        return !w->callbacks.in_lab(w->callbacks.context, ip);
    for (int i = 0; i < s->count && s->kind == NAME; i++)
        if (mcf_ip6_same(&s->addresses[i], ip))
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
            fits(w, &e->from, &t->from, t->six) && fits(w, &e->to, &t->to, t->six))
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

static size_t lowest(int six) { return six ? MCF_IP6_HEADER : MCF_IP_HEADER; }

/* Finds what is behind the headers of an IPv6 packet. */
static void read_headers6(const uint8_t *ip, size_t n, packet *x)
{
    size_t at = MCF_IP6_HEADER;
    int next = ip[6];
    while ((next == 0 || next == 43 || next == 44 || next == 60) && !x->later) { /* hop-by-hop, routing, fragment, destination */
        if (n < at + 8) {
            x->unclear = 1;
            return;
        }
        if (next == 44) {
            const uint32_t bits = mcf_get16(ip + at + 2);
            x->split = (bits & 0xFFF9) != 0;
            x->later = (bits & 0xFFF8) != 0;
            x->id = mcf_get32(ip + at + 4);
        }
        const size_t length = next == 44 ? 8 : (size_t)(ip[at + 1] + 1) * 8;
        next = ip[at];
        at += length;
    }
    /* Rules for ICMP are for both kinds. */
    x->t.protocol = (uint8_t)(next == MCF_ICMP6 ? MCF_ICMP : next);
    x->l4 = ip + (n > at ? at : n);
    x->rest = n > at ? n - at : 0;
    x->unclear = !x->later && x->rest < 8 && (next == MCF_TCP || next == MCF_UDP || next == MCF_ICMP6 || at > n);
    x->unclear |= mcf_ip6_is_ip(&x->t.from, NULL) || mcf_ip6_is_ip(&x->t.to, NULL); /* it must not look like one of IPv4 */
}

/* Reads who talks to whom, given an IP packet, of which n bytes are there, at least the shortest header. */
static packet read_packet(const uint8_t *ip, size_t n)
{
    packet x = {.t.six = ip[0] >> 4 == 6};
    talk *t = &x.t;
    if (t->six) {
        t->from = mcf_ip6_at(ip + 8);
        t->to = mcf_ip6_at(ip + 24);
        read_headers6(ip, n, &x);
    } else {
        const size_t header = (size_t)(ip[0] & 15) * 4;
        const uint32_t bits = mcf_get16(ip + 6);
        t->from = mcf_ip6_from_ip(mcf_get32(ip + 12));
        t->to = mcf_ip6_from_ip(mcf_get32(ip + 16));
        t->protocol = ip[9];
        x.l4 = ip + (n > header ? header : n);
        x.rest = n > header ? n - header : 0;
        x.split = (bits & 0x3FFF) != 0;
        x.later = (bits & 0x1FFF) != 0;
        x.id = (uint32_t)ip[9] << 16 | mcf_get16(ip + 4);
    }
    if (x.later || x.rest < 8 || x.unclear)
        return x;
    const int ask = t->six ? MCF_IP6_PING : 8, answer = t->six ? MCF_IP6_PONG : 0;
    if (t->protocol == MCF_TCP || t->protocol == MCF_UDP) {
        t->from_port = mcf_get16(x.l4);
        t->to_port = mcf_get16(x.l4 + 2);
    } else if (t->protocol == MCF_ICMP && (x.l4[0] == ask || x.l4[0] == answer)) {
        const uint16_t number = mcf_get16(x.l4 + 4);
        t->from_port = x.l4[0] == ask ? number : PING;
        t->to_port = x.l4[0] == ask ? PING : number;
    }
    return x;
}

/* Whether this is an error about something that was sent. It has the beginning of that. */
static int is_error(const packet *x)
{
    const int type = x->rest ? x->l4[0] : -1;
    return x->t.protocol == MCF_ICMP && !x->later && !x->unclear && x->rest >= 8 + lowest(x->t.six) + 8 &&
           (x->t.six ? type >= MCF_IP6_UNREACHABLE && type <= 4 : type == 3 || type == 11 || type == 12) &&
           (x->t.six ? x->l4[8] >> 4 == 6 : x->l4[8] >> 4 == 4 && (x->l4[8] & 15) >= 5);
}

static flow *set_of(mcf_firewall *w, int router, const talk *t)
{
    /* The same for both directions. */
    uint32_t both = 0;
    for (int i = 0; i < 16; i += 4)
        both = both * 31 + (mcf_get32(t->from.b + i) ^ mcf_get32(t->to.b + i));
    uint32_t h = both * 2654435761u ^ (uint32_t)(t->from_port + t->to_port) * 40503u ^ (uint32_t)t->protocol << 8 ^ (uint32_t)router;
    return w->flows[(h ^ h >> 16) % SETS];
}

static flow *find_flow(mcf_firewall *w, int router, const talk *t, int64_t now)
{
    flow *set = set_of(w, router, t);
    for (int i = 0; i < WAYS; i++) {
        flow *f = &set[i];
        const talk *o = &f->t;
        if (!f->used || f->router != router || o->protocol != t->protocol ||
            !((mcf_ip6_same(&o->from, &t->from) && mcf_ip6_same(&o->to, &t->to) && o->from_port == t->from_port && o->to_port == t->to_port) ||
              (mcf_ip6_same(&o->from, &t->to) && mcf_ip6_same(&o->to, &t->from) && o->from_port == t->to_port && o->to_port == t->from_port)))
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

/* The rules cannot be asked about a packet whose ports are hidden, so it passes only where all do. */
static mcf_verdict judge_unclear(mcf_firewall *w, int router)
{
    count(w, router, REST);
    return place(w, router, 1) == w->count && w->rest[router] == MCF_ALLOW ? MCF_ALLOW : MCF_BLOCK;
}

static mcf_verdict judge(mcf_firewall *w, int router, const packet *x, int64_t now)
{
    const talk t = x->t;
    if (x->unclear)
        return judge_unclear(w, router);
    if (is_error(x)) {
        const packet about = read_packet(x->l4 + 8, x->rest - 8);
        flow *f = find_flow(w, router, &about.t, now);
        if (f && passes(w, f))
            return MCF_ALLOW;
    }
    if (x->later) {
        const int rule = first_rule(w, router, &t, 0);
        count(w, router, rule);
        return verdict_of(w, router, rule);
    }
    const int flags = t.protocol == MCF_TCP && x->rest >= 14 ? x->l4[13] : 0;
    flow *f = find_flow(w, router, &t, now);
    if (f && f->closed && (flags & (SYN | ACK)) == SYN) { /* the same ports are used again */
        f->used = 0;
        f = NULL;
    }
    if (f && passes(w, f)) {
        f->last = now;
        if (flags & FIN)
            f->fins |= mcf_ip6_same(&f->t.from, &t.from) && f->t.from_port == t.from_port ? 1 : 2;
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
    const packet x = read_packet(p + MCF_ETH, n - MCF_ETH);
    const mcf_ip6 *from = &x.t.from, *to = &x.t.to;
    if (!x.split)
        return judge(w, router, &x, now);
    /* Each router on the way remembers the packet in its own place. */
    piece *known = &w->pieces[(mcf_get32(from->b + 12) ^ mcf_get32(to->b + 12) ^ x.id * 31u ^ (uint32_t)router * 7u) % PIECES];
    if (x.later && known->used && known->router == router && mcf_ip6_same(&known->from, from) && mcf_ip6_same(&known->to, to) &&
        known->id == x.id && now - known->time < PIECE_MS)
        return known->verdict;
    const mcf_verdict verdict = judge(w, router, &x, now);
    if (!x.later)
        *known = (piece){*from, *to, x.id, router, 1, verdict, now};
    return verdict;
}

void mcf_firewall_sent(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now)
{
    const talk t = read_packet(p + MCF_ETH, n - MCF_ETH).t;
    if (!find_flow(w, router, &t, now))
        remember(w, router, &t, OWN, now);
}
