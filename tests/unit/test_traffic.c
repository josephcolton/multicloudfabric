/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sends traffic through a small network with a simulated clock. */
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"

enum { MS = 1000000 };

static mcf_topology *t;
static mcf_fabric *f;
static int64_t now;
static int seen; /* frames at the host */
static uint8_t last[MCF_ETH_MAX];
static size_t last_length;

static const char network[] =
    "[global]\nversion=1\n[routers]\nr1|R\n-iface|a|address=10.0.1.1/24\n-iface|b|address=10.0.2.1/24|dhcp=server\n"
    "[switches]\ns1|S\n-iface|intX\ns2|S\n-iface|intX\n[hosts]\nvm|V\n-iface|int1\n"
    "[test-hosts]\ngen|G\n-iface|int1|address=10.0.1.10/24\n"
    "-send|web|sink|udp|rate=8mbps|size=986\n"
    "-send|bulk|sink.int1|udp|port=6000|from-port=7000|rate=4mbps|total=1mb\n"
    "-send|echoes|r1|icmp|rate=800kbps|size=986\n"
    "sink|K\n-iface|int1|address=10.0.2.10/24\n-listen|udp|5001\n-listen|udp|6000|start=auto\n"
    "[links]\ngen.int1|s1.intX\nr1.a|s1.intX\nr1.b|s2.intX\nsink.int1|s2.intX\nvm.int1|s2.intX\n";

static void to_host(void *context, int iface, const uint8_t *frame, size_t n)
{
    (void)context, (void)iface;
    if (n >= 42 && mcf_get16(frame + 12) == MCF_TYPE_IP)
        seen++;
    memcpy(last, frame, n);
    last_length = n;
}

static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context, (void)device, (void)frame, (void)n;
    CHECK(!"traffic must stay in the network");
}

static void wait_for(int ms)
{
    for (int i = 0; i < ms; i++) {
        now += MS;
        mcf_fabric_run(f, now);
        if (i % 200 == 0)
            mcf_fabric_tick(f, now);
    }
}

static mcf_flow_status stream(const char *name)
{
    mcf_flow_status s = {0};
    for (int i = 0; mcf_traffic_stream(mcf_fabric_traffic(f, now), i, now, &s); i++)
        if (!strcmp(s.set.name, name))
            return s;
    CHECK(!"there is no such stream");
    return s;
}

static mcf_listener_status listener(unsigned port)
{
    mcf_listener_status l = {0};
    for (int i = 0; mcf_traffic_listener(mcf_fabric_traffic(f, now), i, &l); i++)
        if (l.set.port == port)
            return l;
    CHECK(!"there is no such listener");
    return l;
}

/* Who sent the last packet to a port, by IPv4. */
static uint32_t from(unsigned port)
{
    const mcf_listener_status l = listener(port);
    uint32_t ip = 0;
    return mcf_ip6_is_ip(&l.from, &ip) ? ip : 0;
}

static int device(const char *name)
{
    int d = 0;
    while (d < t->device_count - 1 && strcmp(t->devices[d].name, name) != 0)
        d++;
    return d;
}

static const char *turn(const char *host, const char *name, int on)
{
    return mcf_traffic_switch(mcf_fabric_traffic(f, now), host ? device(host) : -1, name, on, now);
}

static void begin(const char *text)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    mcf_fabric_free(f);
    CHECK(mcf_topology_parse(t, text) || (puts(t->error), 0));
    f = mcf_fabric_new(t, &callbacks, NULL, 0xC0000203, 1);
    now = 1000 * (int64_t)MS;
    seen = 0;
    wait_for(300);
}

static const char *set(const char *name, const char *to, const char *kind, const char *a, const char *b)
{
    char text[5][40], *field[5];
    const char *all[5] = {name, to, kind, a, b};
    int n = 0;
    for (; n < 5 && all[n]; n++) {
        snprintf(text[n], sizeof text[n], "%s", all[n]);
        field[n] = text[n];
    }
    mcf_flow s = {.device = device("gen")};
    const char *wrong = mcf_flow_read(&s, field, n);
    return wrong ? wrong : mcf_traffic_add_stream(mcf_fabric_traffic(f, now), &s, now);
}

static int near(double value, double expected) { return value >= expected * 0.99 - 1 && value <= expected * 1.01 + 1; }

static void test_rates(void)
{
    begin(network);
    wait_for(1000);
    CHECK(!stream("web").sent && stream("web").state == MCF_STREAM_OFF); /* nothing by itself */
    CHECK(!listener(5001).on && listener(6000).on);
    CHECK(!turn(NULL, NULL, 1));
    wait_for(1000);
    /* 8 Mbps in frames of 1000 bytes is 1000 a second, and nothing is lost at the start. */
    mcf_flow_status web = stream("web"), pings = stream("echoes");
    CHECK(web.known && near((double)web.sent, 1000) && web.sent_bytes == web.sent * 1000 && web.received == web.sent && !web.lost);
    CHECK(near((double)web.elapsed_ms, 1000) && web.state == MCF_STREAM_RUNNING && !web.note[0]);
    CHECK(near((double)pings.sent, 100) && pings.received == pings.sent && !pings.lost);
    CHECK(listener(5001).packets == web.sent && listener(5001).bytes == web.sent_bytes && from(5001) == 0x0A00010A);
    /* A link counts the same: all three streams. */
    mcf_pipe *link = mcf_fabric_link(f, mcf_topology_find(t, "gen"));
    CHECK(near((double)link->bytes, 1000000 + 500000 + 100000 + 142));
    wait_for(1500); /* the total of exactly 1 MB takes two seconds */
    mcf_flow_status bulk = stream("bulk");
    CHECK(bulk.state == MCF_STREAM_DONE && bulk.sent_bytes == 1000000 && bulk.received_bytes == 1000000 && near((double)bulk.elapsed_ms, 2000));
    /* A stopped one stays stopped, and begins anew. */
    CHECK(!turn("gen", "web", 0));
    const uint64_t sent = stream("web").sent;
    wait_for(500);
    CHECK(stream("web").sent == sent && stream("web").state == MCF_STREAM_OFF && stream("echoes").state == MCF_STREAM_RUNNING);
    CHECK(!turn("gen", "web", 1));
    wait_for(100);
    CHECK(stream("web").sent < 110 && !stream("web").lost);
    /* Its rate can change while it runs, and then its counts go on. */
    CHECK(!set("web", "sink", "udp", "rate=16mbps", "size=986"));
    const uint64_t before = stream("web").sent;
    CHECK(before > 0);
    wait_for(1000);
    CHECK(near((double)(stream("web").sent - before), 2000));
    CHECK(turn("gen", "nothing", 1) && turn("sink", "udp/5002", 0) && !turn("sink", "udp/5001", 0) && turn("r1", NULL, 1));
    CHECK(!mcf_traffic_remove(mcf_fabric_traffic(f, now), device("gen"), "web") && mcf_traffic_remove(mcf_fabric_traffic(f, now), device("gen"), "web"));
}

static void test_impaired(void)
{
    begin(network);
    mcf_pipe *link = mcf_fabric_link(f, mcf_topology_find(t, "gen"));
    CHECK(mcf_settings_apply(&link->settings, "delay=30ms") && !turn("sink", NULL, 1) && !turn("gen", "web", 1));
    wait_for(2100);
    mcf_flow_status s = stream("web");
    CHECK(s.received > 1900 && !s.lost && near((double)s.delay_us / (double)s.received, 30000)); /* one way */
    /* Half the bandwidth that it needs: half is dropped, and counted. */
    CHECK(mcf_settings_apply(&link->settings, "bandwidth=4mbps"));
    wait_for(10000);
    const mcf_flow_status then = stream("web");
    CHECK(near((double)(then.received - s.received), 5000) && then.lost > 4500 && then.lost < 5100);
    /* Nothing listens there any more, which comes back as an answer. */
    CHECK(!turn("sink", "udp/5001", 0));
    wait_for(500);
    CHECK(!strcmp(stream("web").note, "nothing listens at that port"));
    /* A cut link: all is lost, also what no later packet can tell of. */
    CHECK(!turn("sink", NULL, 1) && !set("web", "sink", "udp", "rate=8mbps", "port=6000"));
    wait_for(2000);
    link->down = 1;
    const uint64_t received = stream("web").received;
    wait_for(5000);
    CHECK(stream("web").received <= received + 1 && stream("web").lost > 1000);
}

/* Packets that do not fit become smaller. */
static void test_sizes(void)
{
    begin(network);
    CHECK(!turn("sink", NULL, 1) && !set("web", "sink", "udp", "rate=8mbps", NULL) && !turn("gen", "web", 1));
    wait_for(1000);
    CHECK(stream("web").sent_bytes == stream("web").sent * 1514);
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "r1.b"))->settings, "mtu=1000"));
    uint64_t bytes = stream("web").received_bytes, packets = stream("web").received;
    wait_for(1000);
    CHECK((stream("web").received_bytes - bytes) == (stream("web").received - packets) * 1014 && stream("web").lost == 1);
    CHECK(mcf_settings_apply(&mcf_fabric_link(f, mcf_topology_find(t, "gen"))->settings, "mtu=600"));
    bytes = stream("web").received_bytes, packets = stream("web").received;
    wait_for(1000);
    CHECK(stream("web").received > packets + 1000 && (stream("web").received_bytes - bytes) == (stream("web").received - packets) * 614);
}

static void test_vm(void)
{
    static const uint8_t mac[6] = {0x52, 0x54, 0, 0, 0, 1};
    uint8_t p[80] = {0};
    begin(network);
    CHECK(!set("tovm", "vm", "udp", "rate=8mbps", "size=986") && !turn("gen", "tovm", 1));
    wait_for(1500);
    CHECK(!stream("tovm").sent && !strcmp(stream("tovm").note, "the address of the destination is not known yet"));
    /* The VM says who it is, and answers who asks for it. */
    memset(p, 255, 6);
    memcpy(p + 6, mac, 6);
    mcf_put16(p + 12, MCF_TYPE_ARP);
    memcpy(p + 14, "\0\1\x08\0\6\4\0\1", 8);
    memcpy(p + 22, mac, 6);
    mcf_put32(p + 28, 0x0A000232);
    mcf_put32(p + 38, 0x0A000201);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 60, now);
    seen = 0;
    wait_for(2500); /* a second is lost, as nobody answers the first ping */
    mcf_flow_status s = stream("tovm");
    CHECK(s.sent > 1000 && !s.known && !s.note[0] && seen == (int)s.sent + 1);
    CHECK(last_length == 1000 && last[23] == MCF_UDP && mcf_get32(last + 30) == 0x0A000232 && mcf_get16(last + 36) == 5001);
    CHECK(!mcf_checksum(mcf_sum(0, last + 14, 20)));
    /* It counts what a VM sends to it too. */
    CHECK(!turn("sink", "udp/5001", 1));
    memset(p, 0, sizeof p);
    mcf_put16(p + 34, 1234);
    mcf_put16(p + 36, 5001);
    mcf_put16(p + 38, 8 + 10);
    mcf_ip_header(p, t->ifaces[mcf_topology_find(t, "sink")].mac, mac, MCF_UDP, 0x0A000232, 0x0A00020A, 8 + 10);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 60, now);
    CHECK(listener(5001).packets == 1 && from(5001) == 0x0A000232);
}

/* Traffic must not leave the network, whatever is asked for. */
static void test_inside(void)
{
    begin(network);
    CHECK(!set("out", "1.1.1.1", "udp", "rate=1mbps", NULL) && !turn("gen", "out", 1));
    wait_for(2000);
    CHECK(!stream("out").sent && !strcmp(stream("out").note, "the destination is not in this network"));
    CHECK(!set("self", "10.0.1.10", "icmp", NULL, NULL) && !turn("gen", "self", 1));
    wait_for(2000);
    CHECK(!stream("self").sent && stream("self").note[0]);
}

static void test_reading(void)
{
    static const char *const wrong[][4] = {
        {"a", "sink", "sctp", NULL}, {"a", "sink", "udp", "rate=5"}, {"a", "sink", "udp", "rate=20gbps"}, {"a", "sink", "udp", "size=63"},
        {"a", "sink", "udp", "ip=5"}, {"a", "10.0.2.10", "udp", "ip=6"}, {"a", "fd00:2::10", "tcp", "ip=4"}, {"a", "fd00:2::10", "udp", "size=83"},
        {"a", "sink", "udp", "port=0"}, {"a", "sink", "udp", "port=65536"}, {"a", "sink", "icmp", "port=5"}, {"a b", "sink", "udp", NULL},
        {"a", "sink", "udp", "total=5"}, {"a", "sink", "udp", "loss=5%"}, {"a", "sink", "tcp", "cc=vegas"}, {"a", "sink", "udp", "cc=reno"}, {"a", "sink", NULL, NULL}};
    static const char *const files[][2] = {
        {"-send|x|nobody|udp", "there is no such device"}, {"-send|x|gen|udp", "the device itself"}, {"-send|x|s1|udp", "a switch has no address"},
        {"-send|x|fe80::1|udp", "not the address of a device"}, {"-send|x|ff02::1|icmp", "not the address of a device"}, {"-send|x|::ffff:a00:20a|udp", "not the address of a device"},
        {"-send|x|sink|udp\n-send|x|sink|icmp", "already has a stream"}, {"-listen|udp|1\n-listen|udp|1", "already listens"},
        {"-listen|icmp|1", "write a listener"}};
    char text[256], name[4][24], all[2048];
    begin(network);
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++)
        CHECK(set(wrong[i][0], wrong[i][1], wrong[i][2], wrong[i][3], NULL) != NULL);
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        const char *at = strstr(network, "-send|web");
        snprintf(all, sizeof all, "%.*s%s\n%s", (int)(at - network), network, files[i][0], at);
        CHECK(!mcf_topology_parse(t, all) && strstr(t->error, files[i][1]) && strstr(t->error, "line "));
    }
    /* What is written is read as the same. */
    CHECK(mcf_topology_parse(t, network));
    mcf_flow s = t->streams[1], again = {.device = s.device};
    s.rate_bps = 1234567;
    s.at_start = 1;
    s.size = 700;
    mcf_flow_format(text, sizeof text, &s);
    CHECK(!strcmp(text, "udp rate=1.234567mbps port=6000 from-port=7000 size=700 total=1mb start=auto"));
    char *field[12] = {name[0], name[1]};
    int n = 2;
    strcpy(name[0], s.name);
    strcpy(name[1], s.to);
    for (char *w = strtok(text, " "); w; w = strtok(NULL, " "))
        field[n++] = w;
    CHECK(!mcf_flow_read(&again, field, n) && again.rate_bps == s.rate_bps && again.port == s.port && again.from_port == s.from_port &&
          again.size == s.size && again.total == s.total && again.at_start && again.type == MCF_FLOW_UDP);
}

/* Two routers with a link between them that has these settings, and a TCP stream across it. */
static void begin_tcp(const char *link, const char *settings)
{
    static char text[2048];
    snprintf(text, sizeof text,
             "[global]\nversion=1\n[routers]\nr1|R\n-iface|a|address=10.0.1.1/24\n-iface|b|address=10.0.3.1/30\n"
             "r2|R\n-iface|a|address=10.0.2.1/24\n-iface|b|address=10.0.3.2/30\n"
             "[test-hosts]\ngen|G\n-iface|int1|address=10.0.1.10/24\n-send|web|sink|tcp%s\n"
             "sink|K\n-iface|int1|address=10.0.2.10/24\n-listen|tcp|5001\n"
             "[links]\ngen.int1|r1.a\nr1.b|r2.b|%s\nr2.a|sink.int1\n", settings, link);
    begin(text);
}

/* The rate at which data arrives in the next seconds, in Mbps, and the widest and narrowest window. */
static double tcp_rate(int seconds, double *most, double *least)
{
    const uint64_t before = stream("web").received_bytes;
    *most = 0, *least = 1e9;
    for (int i = 0; i < seconds * 50; i++) {
        wait_for(20);
        const double window = stream("web").tcp.window;
        *most = window > *most ? window : *most;
        *least = window < *least ? window : *least;
    }
    return (double)(stream("web").received_bytes - before) * 8e-6 / seconds;
}

static void test_tcp(void)
{
    double most, least, rate;
    /* 10 Mbps, 40 ms and a queue of 100 ms hold about 117 packets. After a loss, CUBIC
     * goes to 70% of its window, Reno to half, and Tahoe to one packet. */
    static const struct { const char *name; double from, to; } kinds[] = {{"|cc=cubic", 78, 86}, {"|cc=reno", 55, 62}, {"|cc=tahoe", 1, 1}};
    for (int k = 0; k < 3; k++) {
        begin_tcp("bandwidth=10mbps|delay=20ms", kinds[k].name);
        CHECK(!turn(NULL, NULL, 1));
        wait_for(5000);
        rate = tcp_rate(30, &most, &least);
        const mcf_flow_status s = stream("web");
        CHECK(rate > (k == 2 ? 9.4 : 9.8) && rate < 10.1);
        CHECK(most > 114 && most < 122 && least >= kinds[k].from && least <= kinds[k].to);
        CHECK(s.known && !s.timeouts && s.lost < s.sent / 50 && s.tcp.rtt_ms > 40 && s.tcp.rtt_ms < 145 && s.phase[0]);
        CHECK(listener(5001).set.tcp && listener(5001).packets >= s.received && from(5001) == 0x0A00010A);
    }
    /* Reno's rate at a random loss of 1% is known: MSS / RTT * sqrt(3 / 2 / loss) is 3.5 Mbps. */
    begin_tcp("bandwidth=100mbps|delay=20ms|loss=1%", "|cc=reno");
    CHECK(!turn(NULL, NULL, 1));
    rate = tcp_rate(200, &most, &least);
    CHECK(rate > 3.1 && rate < 4.0);
    /* With a short round trip, CUBIC grows by 9/17 of a packet for each, as Reno would do with a
     * window lowered to 70%. So it is back where it was after 0.3 * 17/9 = 0.57 times that window,
     * in round trips, and not sooner if that was lower than the time before (RFC 9438, 4.3). */
    begin_tcp("bandwidth=100mbps|delay=5ms|loss=0.5%", "|cc=cubic");
    CHECK(!turn(NULL, NULL, 1));
    double before = 0, soonest = 1e9;
    int64_t lowered = 0;
    int back = 0;
    mcf_tcp_moment last = stream("web").tcp;
    for (int i = 0; i < 100000; i++) {
        wait_for(1);
        const mcf_tcp_moment m = stream("web").tcp;
        if (m.threshold != last.threshold) {
            before = last.window;
            lowered = now;
        } else if (before > 20 && m.window >= before) {
            const double trips = (double)(now - lowered) / MS / m.rtt_ms / before;
            soonest = trips < soonest ? trips : soonest;
            before = 0;
            back++;
        }
        last = m;
    }
    CHECK(back > 20 && soonest > 0.55 && soonest < 0.67);
    /* So many bytes of data, and no more, however bad the link is. */
    for (int k = 0; k < 3; k++) {
        char text[64];
        snprintf(text, sizeof text, "%s|total=1mb", kinds[k].name);
        begin_tcp("bandwidth=20mbps|delay=5ms|loss=10%|jitter=3ms", text);
        CHECK(!turn(NULL, NULL, 1));
        for (int i = 0; i < 300 && stream("web").state != MCF_STREAM_DONE; i++)
            wait_for(1000);
        const mcf_flow_status s = stream("web");
        const uint64_t packets = (1000000 + 1459) / 1460;
        CHECK(s.state == MCF_STREAM_DONE && s.received == packets && s.received_bytes == 1000000 + packets * 54 && s.lost > 0);
        wait_for(20000);
        CHECK(stream("web").sent == s.sent && mcf_fabric_next(f) > now); /* and then it is quiet */
    }
}

static void test_tcp_trouble(void)
{
    double most, least;
    /* Nobody listens: it says so, and tries again until somebody does. */
    begin_tcp("bandwidth=10mbps|delay=5ms", "|rate=2mbps");
    CHECK(!turn("gen", NULL, 1));
    wait_for(1500);
    CHECK(!stream("web").sent && stream("web").state == MCF_STREAM_WAITING && !strcmp(stream("web").note, "nothing listens at that port"));
    CHECK(!turn("sink", NULL, 1));
    wait_for(2500);
    CHECK(near(tcp_rate(10, &most, &least), 2)); /* no more than was asked for */
    CHECK(!stream("web").lost && !stream("web").note[0]);
    /* A cut link: it goes on by itself afterwards. */
    mcf_pipe *link = mcf_fabric_link(f, mcf_topology_find(t, "r1.b"));
    link->down = 1;
    wait_for(5000);
    CHECK(stream("web").timeouts > 1 && stream("web").tcp.window == 1);
    link->down = 0;
    wait_for(12000);
    CHECK(near(tcp_rate(5, &most, &least), 2));
    /* The rate can change while it runs, and a smaller MTU is found out. */
    const uint64_t sent = stream("web").sent;
    CHECK(!set("web", "sink", "tcp", "rate=4mbps", NULL));
    wait_for(1000);
    CHECK(stream("web").sent > sent && near(tcp_rate(5, &most, &least), 4));
    CHECK(mcf_settings_apply(&link->settings, "mtu=800"));
    wait_for(3000);
    const uint64_t bytes = stream("web").received_bytes, packets = stream("web").received;
    CHECK(near(tcp_rate(5, &most, &least), 4));
    CHECK(stream("web").received_bytes - bytes == (stream("web").received - packets) * 814);
    /* The listener stops, and so the connection is refused; then both are off. */
    CHECK(!turn("sink", NULL, 0));
    wait_for(500);
    CHECK(stream("web").state == MCF_STREAM_WAITING && !strcmp(stream("web").note, "nothing listens at that port"));
    CHECK(!turn(NULL, NULL, 0));
    wait_for(500);
    CHECK(stream("web").state == MCF_STREAM_OFF && mcf_fabric_next(f) > now);
}

/* What happened to the window is remembered, for a graph. */
static void test_moments(void)
{
    static mcf_tcp_moment past[MCF_TCP_MOMENTS];
    begin_tcp("bandwidth=10mbps|delay=20ms", "|cc=reno");
    CHECK(!turn(NULL, NULL, 1));
    wait_for(20000);
    const int n = mcf_traffic_moments(mcf_fabric_traffic(f, now), device("gen"), "web", now - 10000 * (int64_t)MS, past, MCF_TCP_MOMENTS);
    CHECK(n > 300 && n < 500);
    for (int i = 1; i < n; i++)
        CHECK(past[i].time >= past[i - 1].time && past[i].window >= 1);
    CHECK(mcf_traffic_moments(mcf_fabric_traffic(f, now), device("gen"), "web", now, past, MCF_TCP_MOMENTS) == 0);
    CHECK(mcf_traffic_moments(mcf_fabric_traffic(f, now), device("gen"), "nothing", 0, past, MCF_TCP_MOMENTS) < 0);
}

/* A stream can begin together with the network. */
static void test_auto(void)
{
    char all[2048];
    snprintf(all, sizeof all, "%s", network);
    char *at = strstr(all, "|size=986\n-send|bulk");
    memmove(at + 11, at + 9, strlen(at + 9) + 1);
    memcpy(at, "|start=auto", 11);
    begin(all);
    wait_for(1000);
    CHECK(stream("web").sent > 500 && stream("bulk").state == MCF_STREAM_OFF && stream("web").set.at_start);
}

int main(void)
{
    t = malloc(sizeof *t);
    if (!t)
        return 1;
    test_rates();
    test_impaired();
    test_sizes();
    test_vm();
    test_inside();
    test_reading();
    test_auto();
    test_tcp();
    test_tcp_trouble();
    test_moments();
    mcf_fabric_free(f);
    free(t);
    FINISH();
}
