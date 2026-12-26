/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "topology/topology.h"

static mcf_topology *t;

#define G "[global]\nversion=1\n"
#define R G "[routers]\nr1|R\n-iface|int1|address=10.0.0.1/24|dhcp=server|range=10.0.0.100-10.0.0.200\n"
#define S "[switches]\ns1|S\n-iface|intX\n"
#define H "[hosts]\na|A\n-iface|int1\nb|B\n-iface|int1\n"

/* The text must be refused with this message. */
static void bad(const char *text, const char *message)
{
    int ok = mcf_topology_parse(t, text);
    if (ok || !strstr(t->error, message)) {
        failures++;
        printf("expected '%s', got '%s' for:\n%s\n", message, ok ? "success" : t->error, text);
    }
}

int main(int argc, char **argv)
{
    char path[1024];
    t = malloc(sizeof *t);
    if (!t || argc < 2)
        return 2;

    snprintf(path, sizeof path, "%s/small-lan.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    CHECK(!strcmp(t->name, "Small LAN") && t->device_count == 5 && t->link_count == 4);
    int r = mcf_topology_find(t, "r1.int2"), server = mcf_topology_find(t, "server");
    CHECK(r >= 0 && !memcmp(t->ifaces[r].mac, "\x02\x4D\x43\xAB\x56\x68", 6));
    CHECK(mcf_topology_peer(t, server) == mcf_topology_find(t, "s1.int3"));
    CHECK(!strcmp(t->devices[t->ifaces[server].device].label, "Server Machine"));
    CHECK(mcf_topology_find(t, "r1") == -1); /* it has two interfaces */
    CHECK(t->reservations[0].host_iface == server && t->reservations[0].router_iface == r);

    snprintf(path, sizeof path, "%s/small-network.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    CHECK(t->ifaces[mcf_topology_find(t, "client")].lan == t->ifaces[mcf_topology_find(t, "r1.int3")].lan);
    CHECK(t->ifaces[mcf_topology_find(t, "client")].lan != t->ifaces[mcf_topology_find(t, "server")].lan);

    /* Windows line endings, spaces, dotted names, settings, default range. */
    CHECK(mcf_topology_parse(t, "\xEF\xBB\xBF" G "[routers]\r\nr1 | R # c\r\n -iface | int1 | "
        "address=10.0.0.1/24 | dhcp=server\r\n[hosts]\r\nx.y|H\r\n-iface|int1\r\n[links]\r\n"
        "x.y.int1|r1.int1|rtt=10ms|loss=1.5%|bandwidth=5mbps|jitter=200us\r\n"));
    CHECK(t->ifaces[0].first == 0x0A000080 && t->ifaces[0].last == 0x0A0000FE);
    CHECK(t->links[0].settings.delay_us == 5000 && t->links[0].settings.jitter_us == 200 &&
          t->links[0].settings.bandwidth_bps == 5000000 && t->links[0].settings.impaired);
    CHECK(t->links[0].settings.loss > 0.01499 && t->links[0].settings.loss < 0.01501);
    CHECK(mcf_topology_parse(t, R S H "[links]\nr1.int1|s1.intX\na.int1|s1.intX|delay=0ms\n"));
    CHECK(!t->links[1].settings.impaired);
    CHECK(!strcmp(t->devices[1].name, "s1"));
    char shown[128];
    CHECK(mcf_topology_parse(t, R S H "[links]\nr1.int1|s1.intX\na.int1|s1.intX|bandwidth=5mbps|queue=400ms\n"));
    CHECK(!t->links[0].settings.queue_us && t->links[1].settings.queue_us == 400000);
    mcf_settings_format(shown, sizeof shown, &t->links[1].settings);
    CHECK(!strcmp(shown, "bandwidth=5mbps queue=400ms"));
    CHECK(!mcf_settings_apply(&t->links[1].settings, "queue=0ms") &&
          !mcf_settings_apply(&t->links[1].settings, "queue=400") &&
          !mcf_settings_apply(&t->links[1].settings, "queue=61s"));

    /* Backbones: each direction uses half of its own round trip. */
    snprintf(path, sizeof path, "%s/multi-cloud-relay.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    int aws = mcf_topology_region(t, "aws.ap-south-2"), az = mcf_topology_region(t, "azure.qatarcentral");
    CHECK(aws >= 0 && az >= 0 && t->ifaces[aws].address == 0x0A010001 && t->region_count == 3);
    CHECK(t->paths[0][1].settings.delay_us == 25250 && t->paths[1][0].settings.delay_us == 25310);
    CHECK(t->paths[0][2].settings.delay_us == 75000 && t->paths[0][2].settings.bandwidth_bps == 5000000);
    CHECK(t->ifaces[mcf_topology_find(t, "source")].lan == t->ifaces[aws].lan &&
          t->ifaces[az].lan != t->ifaces[aws].lan && t->reservation_count == 3);
#define B G "[backbones]\nc|C\n-region|a.x|address=10.1.0.1/24|nat\n-region|b.y|address=10.2.0.1/24\n"
    CHECK(mcf_topology_parse(t, B "-path|a.x|b.y|rtt=200ms|loss=1%\n") && t->ifaces[2].nat &&
          t->paths[1][0].settings.delay_us == 100000 && !t->paths[0][1].settings.bandwidth_bps);
    /* A path's queue is kept when its delay and bandwidth come from a metrics file. */
    snprintf(path, sizeof path, G "[backbones]\nc|C\n-path|aws.af-south-1|aws.ap-southeast-2|queue=400ms\n"
        "-region|aws.af-south-1|address=10.1.0.1/24\n-region|aws.ap-southeast-2|address=10.2.0.1/24\n"
        "-metrics|%s/summary-20250202-0000.metrics|delay=rtt-ms|bandwidth=kbps\n", argv[1]);
    CHECK(mcf_topology_parse(t, path) && t->paths[1][0].settings.queue_us == 400000 &&
          t->paths[0][1].settings.delay_us == 203500 && t->paths[0][1].settings.bandwidth_bps == 5000000);
    snprintf(path, sizeof path, B "-metrics|%s/summary-20250202-0000.metrics|delay=rtt-ms|bandwidth=kbps\n", argv[1]);
    bad(path, "no entry from 'a.x' to 'b.y'");
    strcat(path, "-path|a.x|b.y|rtt=1ms|bandwidth=1gbps\n");
    CHECK(mcf_topology_parse(t, path));
    bad(B "-path|a.x|c.z|rtt=1ms\n", "no region 'c.z'");
    bad(B "-metrics|none.metrics|delay=rtt-ms|bandwidth=kbps\n", "cannot be opened");
    bad(B "-metrics|none.metrics|delay=ms|bandwidth=kbps\n", "write metrics like");
    bad(G "[backbones]\nc|C\n-region|a|dhcp=server\n", "needs 'address='");

    /* Connected routers and test hosts. */
    snprintf(path, sizeof path, "%s/three-routers.topology", argv[1]);
    CHECK(mcf_topology_load(t, path));
    CHECK(t->routing == MCF_BY_HOPS && t->device_count == 9);
    int echo = mcf_topology_find(t, "test2");
    CHECK(echo >= 0 && t->devices[t->ifaces[echo].device].type == MCF_TEST &&
          t->ifaces[echo].address == 0x0A00020A && t->ifaces[echo].gateway == 0x0A000201);
#define E(iface) R S "[echo-hosts]\ne|E\n-iface|int1" iface "\n[links]\nr1.int1|s1.intX\ne.int1|s1.intX\n"
    CHECK(mcf_topology_parse(t, E("|address=10.0.0.9/24|gateway=10.0.0.8")) && t->ifaces[2].gateway == 0x0A000008);
    CHECK(mcf_topology_parse(t, G "routing=latency\n") && t->routing == MCF_BY_LATENCY);
    CHECK(mcf_topology_parse(t, G "routing=throughput\n") && t->routing == MCF_BY_THROUGHPUT);
    CHECK(mcf_topology_parse(t, G "routing=hops\n") && t->routing == MCF_BY_HOPS);

    /* Routes that were set by hand. The next router's address need not be in use. */
#define HAND(routes) G "routing=manual\n[routers]\nr1|R\n" routes "-iface|a|address=10.0.1.1/24\n-iface|b|address=10.0.12.1/30\n"
    char subnet[24];
    CHECK(mcf_topology_parse(t, HAND("-route|10.0.2.9/24|10.0.12.2\n-route|default|10.0.1.77\n-route|10.0.1.64/26|10.0.12.2\n")) &&
          t->routing == MCF_MANUAL && t->routes.count == 3);
    CHECK(t->routes.list[0].network == 0x0A000200 && t->routes.list[0].mask == 0xFFFFFF00u && t->routes.list[0].via == 0x0A000C02);
    CHECK(!t->routes.list[1].network && !t->routes.list[1].mask && t->routes.list[1].via == 0x0A00014D);
    mcf_format_subnet(subnet, t->routes.list[2].network, t->routes.list[2].mask);
    CHECK(!strcmp(subnet, "10.0.1.64/26"));
    mcf_format_subnet(subnet, 0, 0);
    CHECK(!strcmp(subnet, "default"));
    bad(HAND("-route|10.0.2.0/24\n"), "line 6: write a route like");
    bad(HAND("-route|server|10.0.12.2\n"), "a route leads to a network");
    bad(HAND("-route|239.0.0.0/8|10.0.12.2\n"), "a route leads to a network");
    bad(HAND("-route|10.0.2.0/24|r2\n"), "must be an address");
    bad(HAND("-route|10.0.2.0/24|10.0.9.9\n"), "one of this router's own networks");
    bad(HAND("-route|10.0.2.0/24|10.0.12.1\n"), "cannot be this router itself");
    bad(HAND("-route|10.0.2.0/24|10.0.12.3\n"), "belongs to the network itself");
    bad(HAND("-route|10.0.1.0/24|10.0.12.2\n"), "is on that network itself");
    bad(HAND("-route|10.0.2.0/24|10.0.12.2\n-route|10.0.2.0/24|10.0.1.2\n"), "already has a route to '10.0.2.0/24'");
    bad(G "[switches]\ns1|S\n-route|default|10.0.0.1\n", "not a setting for this kind");

    /* Firewall rules. Devices can come later in the file. */
#define WALL(rules) R rules S H
    char what[24];
    CHECK(mcf_topology_parse(t, WALL("-rule|allow|any|b|tcp/80\n-rule|reject|a.int1|internet|udp/5000-5010\n-rule|block|10.0.0.0/8|r1|icmp\n-otherwise|block\n")) &&
          t->rules.count == 3 && t->rules.otherwise[0] == MCF_BLOCK && t->rules.otherwise[1] == MCF_ALLOW);
    CHECK(t->rules.list[1].verdict == MCF_REJECT && t->rules.list[1].protocol == 17 && t->rules.list[1].first == 5000 && t->rules.list[1].last == 5010);
    for (int i = 0; i < 3; i++) {
        mcf_rule_service(what, &t->rules.list[i]);
        CHECK(!strcmp(what, i == 0 ? "tcp/80" : i == 1 ? "udp/5000-5010" : "icmp"));
    }
    bad(WALL("-rule|allow|any|b\n"), "write a rule like");
    bad(WALL("-rule|permit|any|b|any\n"), "write a rule like");
    bad(WALL("-rule|allow|any|z|any\n"), "no such device");
    bad(WALL("-rule|allow|s1|any|any\n"), "a switch has no address");
    bad(WALL("-otherwise|no\n"), "fit no rule");
    static const char *const services[] = {"icmp/8", "tcp/", "tcp/0", "tcp/65536", "tcp/80-", "tcp/90-80", "tcp/80x", "tcpx", "sctp", "udp/-5", "tcp/1-2-3"};
    for (size_t i = 0; i < sizeof services / sizeof *services; i++) {
        snprintf(path, sizeof path, WALL("-rule|allow|any|any|%s\n"), services[i]);
        bad(path, "a rule is for");
    }
    bad(G "[test-hosts]\ne|E\n-iface|int1|address=10.0.0.9/24\n-otherwise|block\n", "not a setting for this kind");
    CHECK(mcf_topology_parse(t, G "[layout]\na|300|120\n" H) && t->devices[0].placed && t->devices[0].x == 300 &&
          t->devices[0].y == 120 && !t->devices[1].placed);
    bad(G H "[layout]\nz|1|1\n", "no device 'z'");
    bad(G H "[layout]\na|1\n", "write a place");
    bad(G H "[layout]\na|1|-1\n", "write a place");
    bad(G H "[layout]\na|1|2x\n", "write a place");
    CHECK(mcf_topology_parse(t, G "mtu=1400\n" H "[links]\na.int1|b.int1\n") && t->links[0].settings.mtu == 1400);
    CHECK(mcf_topology_parse(t, G H "[links]\na.int1|b.int1|mtu=576\n") && t->mtu == 1500 && t->links[0].settings.mtu == 576);
    CHECK(!t->links[0].settings.impaired);
    CHECK(mcf_topology_parse(t, G "mtu=9000\n" H "[links]\na.int1|b.int1|mtu=576\n") && t->mtu == 9000);
    mcf_settings_format(shown, sizeof shown, &t->links[0].settings);
    CHECK(!strcmp(shown, "mtu=576"));
    bad(G "mtu=9001\n", "line 3: '9001' is not a valid MTU");
    bad(G "mtu=1400x\n", "not a valid MTU");
    bad(G H "[links]\na.int1|b.int1|mtu=575\n", "from 576 to 9000");
    CHECK(mcf_topology_parse(t, G) && t->reroute_ms == MCF_REROUTE_MS);
    CHECK(mcf_topology_parse(t, G "reroute=2.5s\n") && t->reroute_ms == 2500);
    CHECK(mcf_topology_parse(t, G "reroute=0ms\n") && t->reroute_ms == 0);
    CHECK(mcf_topology_parse(t, G "reroute=off\n") && t->reroute_ms == -1);
#define TIMED G "[routers]\nr|R\n-iface|a|address=10.0.0.1/24\n[test-hosts]\ne|E\n-iface|i|address=10.0.0.2/24\n-listen|udp|7\n" \
          "[hosts]\nh|H\n-iface|i\n[links]\nr.a|e.i\n[events]\n"
    CHECK(mcf_topology_parse(t, TIMED "2min|link|r.a|down\n0.5s|power|r|off\n10s|traffic|stop\n1s|traffic|start|e|udp/7\n9s|link|e.i|rtt=20ms|loss=2%\n"));
    CHECK(t->event_count == 5 && t->events[0].at_ms == 120000 && t->events[1].at_ms == 500 && !strcmp(t->events[4].what, "link|e.i|rtt=20ms|loss=2%"));
    char at[24];
    mcf_event_time(at, 2500);
    CHECK(!strcmp(at, "2.5s") && !t->events_at_start && mcf_topology_parse(t, G "events=auto\n") && t->events_at_start);
    bad(TIMED "10|link|r.a|down\n", "line 16: an event begins with a time");
    bad(TIMED "10s\n", "an event begins with a time");
    bad(TIMED "10s|link|r.b|down\n", "no link at that interface");
    bad(TIMED "10s|link|h.i|down\n", "no link at that interface");
    bad(TIMED "10s|link|r.a\n", "write what changes");
    bad(TIMED "10s|link|r.a|sideways\n", "a link or path is changed with");
    bad(TIMED "10s|link|r.a|delay=5ms|rtt=5ms\n", "use only one");
    bad(TIMED "10s|power|h|off\n", "its own power");
    bad(TIMED "10s|power|x|off\n", "no device");
    bad(TIMED "10s|power|r|maybe\n", "'on' or 'off'");
    bad(TIMED "10s|path|a|b|down\n", "not two regions");
    bad(TIMED "10s|traffic|start|r\n", "no test host");
    bad(TIMED "10s|traffic|start|e|web\n", "no stream, listener");
    bad(TIMED "10s|dance\n", "write an event like");
#undef TIMED
    bad(G "reroute=5\n", "line 3: 'reroute=5' is not valid");
    bad(G "reroute=601s\n", "is not valid");
    bad(G "routing=fast\n", "line 3: 'fast' is not a way");
    bad(E(""), "needs an address");
    bad(E("|dhcp=server"), "not a setting for a test host");
    bad(E("|address=10.0.0.9/24|gateway=10.0.1.1"), "gateway must be");
    bad(E("|address=10.0.0.9/24|gateway=x"), "not a valid address");
    bad(E("|address=10.0.0.9/24\n-iface|int2|address=10.0.0.8/24"), "only one interface");
    bad(E("|address=10.0.1.9/24"), "must be in the same subnet");
    bad(E("|address=10.0.0.9/25"), "must be in the same subnet");
    bad(E("|address=10.0.0.1/24"), "the same address");
    bad(E("|address=10.0.0.150/24"), "in the DHCP range");
    bad(R "-reserve|a.int1|10.0.0.9\n" S H "[echo-hosts]\ne|E\n-iface|int1|address=10.0.0.9/24\n[links]\n"
        "r1.int1|s1.intX\ne.int1|s1.intX\na.int1|s1.intX\n", "reserved for a host, but 'e'");
#define TWO(a, b) G "[routers]\nr1|R\n-iface|i|address=" a "\nr2|R\n-iface|i|address=" b "\n"
#define JOIN "[links]\nr1.i|r2.i\n"
    CHECK(mcf_topology_parse(t, TWO("10.0.0.1/30", "10.0.0.2/30") JOIN));
    CHECK(mcf_topology_parse(t, TWO("10.0.0.1/30", "10.0.0.2/30"))); /* as after removing the link */
    bad(TWO("10.0.0.1/30", "10.0.0.5/30") JOIN, "line 7: 'r1' and 'r2' are on the same network");
    bad(TWO("10.0.0.1/30", "10.0.0.1/30") JOIN, "the same address");
    bad(TWO("10.0.0.1/24|dhcp=server", "10.0.0.2/24|dhcp=server") JOIN, "both run DHCP");
    bad(TWO("10.0.0.1/24", "10.0.0.2/24") S H "[links]\nr1.i|a.int1\nr2.i|b.int1\n", "overlaps");

    bad("", "version=1");
    bad("[global]\nversion=2\n", "line 2: version '2'");
    bad(G "color=red\n", "line 3: 'color=red'");
    bad(G "[rooters]\n", "no section called 'rooters'");
    bad(G "[hosts]\n-iface|int1\n", "must follow the device");
    bad(G H "A|again\n", "already a device named 'a'");
    bad(G "[hosts]\na b|A\n", "not a valid device");
    bad(G "[hosts]\n../a|A\n", "not a valid device");
    bad(G "[hosts]\na|A\n-iface|int1|address=10.0.0.1/24\n", "not a setting for this kind");
    bad(G "[routers]\nr|R\n-iface|i|address=10.0.0.0/24\n", "network or broadcast");
    bad(G "[routers]\nr|R\n-iface|i|address=10.0.0.256/24\n", "not a valid address");
    bad(G "[routers]\nr|R\n-iface|i|address=10.0.0.1/24|range=10.0.1.5-10.0.1.9\n", "outside");
    bad(G "[routers]\nr|R\n-iface|i|address=10.0.0.1/24|range=10.0.0.1-10.0.0.9\n", "own address");
    bad(G "[routers]\nr|R\n-iface|i\n", "needs either");
    bad(G "[routers]\nr|R\n-iface|i|address=10.0.0.1/24\n-iface|j|address=10.0.0.129/25\n", "overlaps");
    bad(R "-reserve|a.int1|10.0.0.150\n" H, "inside the DHCP range");
    bad(R "-reserve|a.int1|10.0.9.9\n" H, "not in a subnet");
    bad(R "-reserve|zz.int1|10.0.0.9\n" H, "no host interface");
    bad(R "-reserve|a.int1|10.0.0.9\n" H, "another network");
    bad(R S H "[links]\nr1.int1|s1.intX\nr1.int1|s1.intX\n", "already connected");
    bad(R S H "[links]\nr1.int1|s9.intX\n", "no interface 's9.intX'");
    bad(R S H "[links]\nr1.int1|s1.intX|delay=5\n", "'delay=5' is not a valid link");
    bad(R S H "[links]\nr1.int1|s1.intX|loss=101%\n", "not a valid link");
    bad(R S H "[links]\nr1.int1|s1.intX|delay=1ms|rtt=1ms\n", "only one of");
    bad(G S "s2|T\n-iface|intX\n[links]\ns1.intX|s2.intX\ns1.intX|s2.intX\n", "line 10: the link between");
    free(t);
    FINISH();
}
