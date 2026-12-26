/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Timed events in failures.topology, with a simulated clock. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "network/schedule.h"

enum { MS = 1000000 };

static mcf_topology *t;
static mcf_fabric *f;
static mcf_schedule *s;
static int64_t now = 5000 * (int64_t)MS;
static int acted;

static void to_host(void *context, int iface, const uint8_t *frame, size_t n) { (void)context, (void)iface, (void)frame, (void)n; }
static void to_internet(void *context, int device, const uint8_t *frame, size_t n) { (void)context, (void)device, (void)frame, (void)n; }

static int device(const char *name)
{
    for (int d = 0; d < t->device_count; d++)
        if (!strcmp(t->devices[d].name, name))
            return d;
    return -1;
}

static mcf_pipe *pipe_at(const char *iface) { return mcf_fabric_link(f, mcf_topology_find(t, iface)); }

/* A small part of what mcfabricd does. */
static const char *act(void *context, const char *what)
{
    char kind[16], a[64], b[64], rest[64] = "";
    (void)context;
    acted++;
    if (sscanf(what, "%15[^|]|%63[^|]|%63[^|]|%63s", kind, a, b, rest) < 3)
        return "too short";
    if (!strcmp(kind, "power")) {
        mcf_fabric_power(f, device(a), !strcmp(b, "on"), now);
    } else if (!strcmp(kind, "traffic")) {
        return mcf_traffic_switch(mcf_fabric_traffic(f, now), device(b), rest[0] ? rest : NULL, !strcmp(a, "start"), now);
    } else {
        mcf_pipe *p[2] = {pipe_at(a), mcf_fabric_link(f, mcf_topology_peer(t, mcf_topology_find(t, a)))};
        for (int k = 0; k < 2; k++)
            if (!strcmp(b, "down") || !strcmp(b, "up"))
                p[k]->down = b[0] == 'd' ? MCF_CUT : 0;
            else
                CHECK(mcf_settings_apply(&p[k]->settings, b));
        mcf_fabric_cut(f, now);
    }
    return NULL;
}

/* As the main loop of mcfabricd, until this many ms after now. */
static void run(int64_t ms)
{
    for (int64_t end = now + ms * MS, tick = now; now < end;) {
        int64_t next = mcf_fabric_next(f), event = mcf_schedule_next(s);
        if (now >= tick) {
            mcf_fabric_tick(f, now);
            tick = now + 200 * MS;
        }
        next = event < next ? event : next;
        next = next < tick ? next : tick;
        now = next > now ? (next < end ? next : end) : now;
        while (mcf_schedule_next(s) <= now) {
            mcf_fabric_run(f, mcf_schedule_next(s));
            mcf_schedule_run(s, now);
        }
        mcf_fabric_run(f, now);
    }
}

static mcf_flow_status stream(const char *name)
{
    mcf_flow_status x;
    for (int i = 0; mcf_traffic_stream(mcf_fabric_traffic(f, now), i, now, &x); i++)
        if (!strcmp(x.set.name, name))
            return x;
    CHECK(0);
    return x;
}

static uint64_t passed(const char *iface) { return pipe_at(iface)->passed; }

static mcf_schedule_state state(int64_t *ms)
{
    int64_t ns;
    const mcf_schedule_state x = mcf_schedule_now(s, now, &ns);
    *ms = ns / MS;
    return x;
}

static mcf_event event(const char *at, const char *a, const char *b, const char *c)
{
    char text[4][64], *word[4] = {text[0], text[1], text[2], text[3]};
    snprintf(text[0], 64, "%s", at);
    snprintf(text[1], 64, "%s", a);
    snprintf(text[2], 64, "%s", b);
    snprintf(text[3], 64, "%s", c);
    mcf_event e;
    const char *wrong = mcf_event_read(t, &e, word, 4);
    CHECK(!wrong);
    return e;
}

static void begin(void)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    mcf_schedule_free(s);
    mcf_fabric_free(f);
    f = mcf_fabric_new(t, &callbacks, NULL, 0, 7);
    s = mcf_schedule_new(t, f, act, NULL);
    if (!f || !s)
        exit(2);
}

/* One run of the example. Returns how many video packets arrived. */
static uint64_t play(void)
{
    int64_t ms, when;
    mcf_event_status e;
    CHECK(!mcf_schedule_start(s, now) && state(&ms) == MCF_SCHEDULE_RUNNING && !ms);
    const int reroutes = mcf_fabric_rerouted(f, &when);
    run(9900);
    CHECK(stream("download").state == MCF_STREAM_RUNNING && stream("video").received > 1500);
    const uint64_t around = passed("r1.int3");
    run(1000); /* the link is cut at 10 s, and nobody has noticed */
    CHECK(pipe_at("r1.int2")->down && passed("r1.int3") == around && mcf_fabric_rerouted(f, &when) == reroutes);
    const uint64_t before = stream("video").received;
    run(1000);
    CHECK(stream("video").received == before);
    run(7000);
    CHECK(mcf_fabric_rerouted(f, &when) == reroutes + 1 && passed("r1.int3") > around + 500 && stream("video").received > before + 800);
    const uint64_t download = stream("download").received_bytes;
    run(1000);
    CHECK(stream("download").received_bytes > download); /* TCP goes on too */
    run(9000);
    CHECK(mcf_fabric_rerouted(f, &when) == reroutes + 2 && !pipe_at("r1.int2")->down);
    run(2000);
    CHECK(!mcf_fabric_is_on(f, device("r3")) && state(&ms) == MCF_SCHEDULE_RUNNING && ms == 30900);
    run(20000);
    CHECK(state(&ms) == MCF_SCHEDULE_DONE && ms == 45000 && mcf_schedule_next(s) == INT64_MAX);
    CHECK(stream("video").state == MCF_STREAM_OFF && pipe_at("r2.int2")->settings.delay_us == 100000 && pipe_at("r2.int2")->settings.loss == 0);
    for (int i = 0; i < 7; i++)
        CHECK(mcf_schedule_event(s, i, &e) && e.state == MCF_EVENT_DONE);
    CHECK(!mcf_schedule_event(s, 7, &e));
    return stream("video").received;
}

int main(int argc, char **argv)
{
    char path[1024];
    int64_t ms;
    mcf_event_status e;
    t = malloc(sizeof *t);
    if (argc < 2 || !t)
        return 2;
    snprintf(path, sizeof path, "%s/failures.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    CHECK(t->event_count == 6 && t->reroute_ms == 2000 && !t->events_at_start);
    /* This test's 'act' takes one change at a time. */
    CHECK(!strcmp(t->events[4].what, "link|r1.int2|delay=100ms|loss=1%"));
    strcpy(t->events[4].what, "link|r1.int2|delay=100ms");
    t->events[t->event_count++] = event("33s", "link", "r1.int3", "delay=5ms"); /* sorted by time */
    begin();
    CHECK(state(&ms) == MCF_SCHEDULE_OFF && mcf_schedule_next(s) == INT64_MAX);
    run(1000);
    CHECK(!acted);

    /* Again and again, with the same result, as everything is put back first. */
    const uint64_t first = play();
    CHECK(acted == 7);
    const uint64_t second = play();
    CHECK(first > 6000 && (first > second ? first - second : second - first) < first / 100);
    mcf_schedule_start(s, now);
    CHECK(mcf_fabric_is_on(f, device("r3")) && pipe_at("r1.int2")->settings.delay_us == 10000 && pipe_at("r1.int3")->settings.delay_us == 30000);
    run(12500);
    CHECK(pipe_at("r1.int2")->down && stream("video").state == MCF_STREAM_RUNNING);

    /* Stopping puts back the link, the ways and the streams at once. */
    mcf_schedule_stop(s, now);
    CHECK(!pipe_at("r1.int2")->down && !pipe_at("r2.int2")->down && stream("video").state == MCF_STREAM_OFF);
    CHECK(state(&ms) == MCF_SCHEDULE_OFF && mcf_schedule_event(s, 0, &e) && e.state == MCF_EVENT_WAITING);
    run(100); /* for what was on its way */
    const uint64_t around = passed("r1.int3");
    mcf_traffic_switch(mcf_fabric_traffic(f, now), device("client"), "video", 1, now); /* started by hand */
    run(1000);
    CHECK(passed("r1.int3") == around && stream("video").received > 100);
    mcf_schedule_start(s, now);
    run(1000);
    mcf_schedule_stop(s, now);
    CHECK(stream("video").state == MCF_STREAM_RUNNING && stream("download").state == MCF_STREAM_OFF);

    /* Events that come and go while it runs. */
    acted = 0;
    mcf_schedule_start(s, now);
    run(9000);
    mcf_event one = event("9500ms", "power", "r3", "off"), late = event("1s", "power", "r2", "off"), wrong = event("9600ms", "traffic", "start", "server");
    CHECK(!mcf_schedule_add(s, &one, now) && !mcf_schedule_add(s, &late, now));
    strcpy(wrong.what, "traffic|start|server|nothing");
    CHECK(!mcf_schedule_add(s, &wrong, now));
    CHECK(mcf_schedule_event(s, 1, &e) && e.state == MCF_EVENT_LATE && e.set.at_ms == 1000 && e.id == 9);
    CHECK(mcf_schedule_event(s, 2, &e) && e.set.at_ms == 9500 && e.id == 8);
    CHECK(mcf_schedule_event(s, 4, &e) && e.set.at_ms == 10000 && !mcf_schedule_remove(s, e.id) && mcf_schedule_remove(s, e.id));
    run(3000);
    CHECK(!pipe_at("r1.int2")->down && !mcf_fabric_is_on(f, device("r3")) && mcf_fabric_is_on(f, device("r2")) && acted == 3);
    CHECK(mcf_schedule_event(s, 3, &e) && e.state == MCF_EVENT_FAILED && strstr(e.note, "no stream"));
    while (mcf_schedule_event(s, 0, &e))
        mcf_schedule_remove(s, e.id);
    CHECK(state(&ms) == MCF_SCHEDULE_DONE);
    mcf_schedule_stop(s, now);
    CHECK(mcf_fabric_is_on(f, device("r3")) && mcf_schedule_start(s, now)); /* there is nothing to start */

    mcf_schedule_free(s);
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
