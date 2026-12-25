/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What traffic costs, in networks with a simulated clock. */
#include <math.h>
#include <stdlib.h>

#include "check.h"
#include "network/fabric.h"
#include "network/packet.h"

enum { MS = 1000000 };

static mcf_topology *t;
static mcf_fabric *f;
static int64_t now;
static int left; /* packets for the internet */

/* One switch is enough: what a sends costs differently for each destination. */
static const char network[] =
    "[global]\nversion=1\ncurrency=EUR\n[routers]\nr1|R\n-iface|int1|address=10.0.0.1/24|dhcp=server\n-iface|int2|address=10.0.9.1/24\n-iface|net|nat\n"
    "[switches]\ns1|S\n-iface|intX\n[hosts]\nvm|V\n-iface|int1\n"
    "[test-hosts]\na|A\n-iface|int1|address=10.0.0.10/24\n-send|x|x|udp|rate=8mbps|total=1mb\n-send|y|y|udp|rate=8mbps|total=2mb\n"
    "-send|z|z|udp|rate=8mbps|total=1mb\n-send|r|10.0.9.1|icmp|rate=8mbps|total=1mb\n-send|vm|vm|udp|rate=8mbps\n"
    "x|X\n-iface|int1|address=10.0.0.11/24\ny|Y\n-iface|int1|address=10.0.0.12/24\nz|Z\n-iface|int1|address=10.0.0.40/24\n"
    "[links]\na.int1|s1.intX\nx.int1|s1.intX\ny.int1|s1.intX\nz.int1|s1.intX\nr1.int1|s1.intX\nvm.int1|s1.intX\n"
    "[egress]\na.int1|x|0.02\na.int1|10.0.0.32/28|0.05\na.int1|r1|0.5\na.int1|default|0.09\nx|a|1\nr1.net|default|0.08\n";

static void to_host(void *context, int iface, const uint8_t *frame, size_t n) { (void)context, (void)iface, (void)frame, (void)n; }
static void to_internet(void *context, int device, const uint8_t *frame, size_t n)
{
    (void)context, (void)device, (void)frame, (void)n;
    left++;
}

static void wait_for(int ms)
{
    for (int i = 0; i < ms; i++) {
        mcf_fabric_run(f, now += MS);
        if (i % 200 == 0)
            mcf_fabric_tick(f, now);
    }
}

static mcf_egress_status rule(const char *from, const char *to)
{
    mcf_egress_status e = {0};
    for (int i = 0; mcf_book_rule(mcf_fabric_egress(f), i, &e); i++)
        if (e.set.iface == mcf_topology_find(t, from) && !strcmp(e.set.to, to))
            return e;
    CHECK(!"there is no such rule");
    return e;
}

static const char *set(const char *from, const char *to, const char *price)
{
    char text[3][40], *field[3] = {text[0], text[1], text[2]};
    mcf_egress e;
    snprintf(text[0], sizeof text[0], "%s", from);
    snprintf(text[1], sizeof text[1], "%s", to);
    snprintf(text[2], sizeof text[2], "%s", price);
    const char *wrong = mcf_egress_read(t, &e, field, 3);
    return wrong ? wrong : mcf_book_set(mcf_fabric_egress(f), &e);
}

static int same(double a, double b) { return fabs(a - b) < 1e-9; }

static void begin(const char *text)
{
    static const mcf_fabric_callbacks callbacks = {to_host, to_internet, NULL};
    mcf_fabric_free(f);
    CHECK(mcf_topology_parse(t, text) || (puts(t->error), 0));
    f = mcf_fabric_new(t, &callbacks, NULL, 0xC0000203, 1);
    left = 0;
    now = 1000 * (int64_t)MS;
    wait_for(300);
}

static void run_stream(const char *name, int ms)
{
    int d = 0;
    while (strcmp(t->devices[d].name, "a") != 0)
        d++;
    CHECK(!mcf_traffic_switch(mcf_fabric_traffic(f, now), d, name, 1, now));
    wait_for(ms);
}

/* The IP packets of a stream of so many bytes of frames, and the ping before it. */
static uint64_t billed(uint64_t frames)
{
    const uint64_t whole = frames / 1514, rest = frames % 1514;
    return whole * 1500 + (rest ? (rest < 78 ? 78 : rest) - 14 : 0) + 64; /* none is smaller than 64 */
}

static void test_rules(void)
{
    begin(network);
    CHECK(!strcmp(t->currency, "EUR") && t->egress_count == 6);
    run_stream("x", 2000);
    CHECK(rule("a", "x").bytes == billed(1000000) && same(rule("a", "x").cost, (double)billed(1000000) * 0.02 / 1e9));
    CHECK(!rule("a", "default").bytes && !rule("a", "10.0.0.32/28").bytes);
    CHECK(rule("x", "a").bytes > 0); /* its answers */
    run_stream("y", 3000);
    run_stream("z", 2000);
    run_stream("r", 2000);
    CHECK(rule("a", "default").bytes == billed(2000000) && rule("a", "10.0.0.32/28").bytes == billed(1000000));
    CHECK(rule("a", "r1").bytes == billed(1000000)); /* any address of a router is that router */
    CHECK(same(mcf_book_cost(mcf_fabric_egress(f), mcf_topology_find(t, "a")),
               rule("a", "x").cost + rule("a", "default").cost + rule("a", "10.0.0.32/28").cost + rule("a", "r1").cost));
    CHECK(mcf_book_cost(mcf_fabric_egress(f), mcf_topology_find(t, "y")) < 0);

    /* A new price is for what is sent from then on. */
    const double before = rule("a", "x").cost;
    CHECK(!set("a.int1", "x", "2"));
    run_stream("x", 2000);
    CHECK(same(rule("a", "x").cost, before + (double)billed(1000000) * 2 / 1e9));
    /* A new rule comes before the default, and so it counts. */
    CHECK(!set("a", "y", "0.01"));
    const uint64_t bytes = rule("a", "default").bytes;
    run_stream("y", 3000);
    CHECK(rule("a", "default").bytes == bytes && rule("a", "y").bytes == billed(2000000));
    CHECK(!mcf_book_remove(mcf_fabric_egress(f), mcf_topology_find(t, "a"), "y") && mcf_book_remove(mcf_fabric_egress(f), mcf_topology_find(t, "a"), "y"));
    mcf_book_clear(mcf_fabric_egress(f));
    CHECK(!rule("a", "x").bytes && rule("a", "x").cost == 0 && rule("a", "x").set.price == 2);
}

/* What is lost on the way has left, but not what the link did not take. */
static void test_losses(void)
{
    begin(network);
    mcf_pipe *link = mcf_fabric_link(f, mcf_topology_find(t, "a"));
    CHECK(mcf_settings_apply(&link->settings, "loss=50%"));
    run_stream("y", 5000);
    CHECK(link->lost > 500 && rule("a", "default").bytes == billed(2000000));
    CHECK(mcf_settings_apply(&link->settings, "loss=0%"));
    link->down = 1;
    run_stream("x", 5000);
    CHECK(!rule("a", "x").bytes);
}

/* A VM, whose address is not in the file, and the internet. */
static void test_vm(void)
{
    static const uint8_t mac[6] = {0x52, 0x54, 0, 0, 0, 1};
    uint8_t p[80] = {0};
    begin(network);
    CHECK(!set("a", "vm", "3"));
    memset(p, 255, 6);
    memcpy(p + 6, mac, 6);
    mcf_put16(p + 12, MCF_TYPE_ARP);
    memcpy(p + 14, "\0\1\x08\0\6\4\0\1", 8);
    memcpy(p + 22, mac, 6);
    mcf_put32(p + 28, 0x0A000082);
    mcf_put32(p + 38, 0x0A000001);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 60, now);
    run_stream("vm", 3000);
    CHECK(rule("a", "vm").bytes > 1000000 && !rule("a", "default").bytes);
    memset(p, 0, sizeof p);
    mcf_ip_header(p, t->ifaces[mcf_topology_find(t, "r1.int1")].mac, mac, MCF_UDP, 0x0A000082, 0x01010101, 40);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 74, now);
    CHECK(left == 1 && rule("r1.net", "default").bytes == 60);
}

static void test_reading(void)
{
    static const char *const wrong[][2] = {
        {"a.int1|x|0.02|3", "write an egress cost"}, {"a.int9|x|1", "no such interface"}, {"s1.int1|x|1", "use the other end"},
        {"a|nobody|1", "no such device"}, {"a|a|1", "the device itself"}, {"a|s1|1", "no address"}, {"a|x|-1", "must be a number"},
        {"a|x|cheap", "must be a number"}, {"a|x|1\na|x|2", "already has"}, {"a|default|1\na|x|2", "must be the last"}};
    char text[4096];
    const size_t n = (size_t)(strstr(network, "[egress]") - network) + 9;
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        snprintf(text, sizeof text, "%.*s%s\n", (int)n, network, wrong[i][0]);
        CHECK(!mcf_topology_parse(t, text) && strstr(t->error, wrong[i][1]) && strstr(t->error, "line "));
    }
    uint32_t net, mask;
    CHECK(mcf_read_subnet("10.1.2.3/8", &net, &mask) && net == 0x0A000000 && mask == 0xFF000000);
    CHECK(mcf_read_subnet("0.0.0.0/0", &net, &mask) && !mask && mcf_read_subnet("1.2.3.4", &net, &mask) && mask == 0xFFFFFFFF);
    CHECK(!mcf_read_subnet("10.0.0.0/33", &net, &mask) && !mcf_read_subnet("10.0.0.0/", &net, &mask) && !mcf_read_subnet("host", &net, &mask));
    CHECK(mcf_topology_parse(t, "[global]\nversion=1\n") && !strcmp(t->currency, "USD"));
}

/* The price for each GB between regions, from the egress files of the examples. */
static double price(const char *from, const char *to)
{
    const mcf_region_path *path = mcf_region_price(t, from, to);
    return path && path->has_price ? path->price : -1;
}

#define CLOUD "[global]\nversion=1\n%s[backbones]\ncloud|Cloud\n-region|aws.us-east-1|address=10.1.0.1/24\n-region|aws.us-east-2|address=10.2.0.1/24|nat\n" \
    "-region|aws.ap-southeast-2|address=10.3.0.1/24\n-region|aws.ap-southeast-4|address=10.4.0.1/24\n-region|aws.af-south-1|address=10.5.0.1/24\n" \
    "-region|gcp.us-central1|address=10.6.0.1/24\n-region|gcp.europe-west1|address=10.7.0.1/24\n-region|own.lab|address=10.8.0.1/24\n"

static void test_cloud_prices(const char *folder)
{
    char text[4096], more[600];
    snprintf(more, sizeof more, "-egress|%s/aws.egress\n-egress|%s/gcp.egress\n%%s", folder, folder);
    char format[4096];
    snprintf(format, sizeof format, CLOUD "%s", "", more);
    snprintf(text, sizeof text, format, "[egress]\naws.us-east-1|gcp.us-central1|0.01\nown.lab|internet|0.5\n");
    CHECK(mcf_topology_parse(t, text) || (puts(t->error), 0));
    CHECK(same(price("aws.us-east-1", "internet"), 0.09) && same(price("aws.us-east-1", "gcp.europe-west1"), 0.09)); /* another cloud is the internet */
    CHECK(same(price("aws.us-east-1", "aws.us-east-1"), 0.02) && same(price("aws.us-east-1", "aws.af-south-1"), 0.02));
    CHECK(same(price("aws.us-east-1", "aws.us-east-2"), 0.01));       /* a region goes before inter-region */
    CHECK(same(price("gcp.us-central1", "gcp.europe-west1"), 0.05));  /* an area, too */
    CHECK(same(price("gcp.us-central1", "gcp.us-central1"), 0.01));
    CHECK(same(price("aws.us-east-1", "gcp.us-central1"), 0.01) && same(price("own.lab", "internet"), 0.5)); /* the topology's own */
    CHECK(price("own.lab", "aws.us-east-1") < 0 && !mcf_region_price(t, "aws.us-east-1", "nowhere"));

    static const char *const wrong[][2] = {
        {"[global]\ncloud=aws\n[region|us-east-1]\ninter-region|1\n", "no price from 'aws.us-east-1' to the internet"},
        {"[global]\n[region|x]\ninternet|1\n", "which cloud"}, {"[global]\ncloud=none\n[region|x]\ninternet|1\n", "no region of that"},
        {"[global]\ncloud=aws\ncurrency=EUR\n", "counts in USD"}, {"[global]\ncloud=aws\nfree=100G\n", "not supported yet"},
        {"[global]\ncloud=aws\n[region|us-east-1]\ninternet|90|10T=85\n", "change with the amount"},
        {"[global]\ncloud=aws\n[region|us-east-1]\ninternet|cheap\n", "not a number"}, {"[global]\ncloud=aws\n[region|us-east-1]\nmoon|1\n", "write a price like"},
        {"[global]\ncloud=aws\n[moon|x]\n", "write [global]"}, {"cloud=aws\n", "does not belong"}, {"[global]\ncloud=aws\ndatasize=lots\n", "write a size"}};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        FILE *file = fopen("test-prices.egress", "wb");
        CHECK(file != NULL);
        fputs(wrong[i][0], file);
        fclose(file);
        snprintf(text, sizeof text, CLOUD "-egress|test-prices.egress\n", "");
        CHECK(!mcf_topology_parse(t, text) && strstr(t->error, wrong[i][1]) && strstr(t->error, "line "));
    }
    remove("test-prices.egress");
    snprintf(text, sizeof text, CLOUD "-egress|nothing.egress\n", "");
    CHECK(!mcf_topology_parse(t, text) && strstr(t->error, "cannot be opened"));
    snprintf(text, sizeof text, CLOUD "[egress]\naws.us-east-1|moon|1\n", "");
    CHECK(!mcf_topology_parse(t, text) && strstr(t->error, "price of a region"));

    /* A path in one direction only. */
    snprintf(text, sizeof text, CLOUD "-path|aws.us-east-1|gcp.us-central1|delay=5ms\n-oneway|aws.us-east-1|gcp.us-central1|delay=9ms\n", "");
    CHECK(mcf_topology_parse(t, text));
    CHECK(mcf_region_price(t, "aws.us-east-1", "gcp.us-central1")->settings.delay_us == 9000 &&
          mcf_region_price(t, "gcp.us-central1", "aws.us-east-1")->settings.delay_us == 5000);
}

static mcf_region_cost cost(const char *from, const char *to)
{
    const int a = mcf_topology_region(t, from), b = mcf_topology_region(t, to);
    return *mcf_book_region(mcf_fabric_egress(f), t->ifaces[a].region, b < 0 ? t->region_count : t->ifaces[b].region);
}

/* What crosses a cloud, stays in a region, or leaves for the internet. */
static void test_cloud(void)
{
    static const uint8_t mac[6] = {0x52, 0x54, 0, 0, 0, 1};
    char text[4096];
    uint8_t p[80] = {0};
    snprintf(text, sizeof text, CLOUD
             "[hosts]\nvm|V\n-iface|int1\n[test-hosts]\na|A\n-iface|int1|address=10.1.0.10/24\n-send|x|b|udp|rate=8mbps|total=1mb\n-send|y|c|udp|rate=8mbps|total=1mb\n"
             "b|B\n-iface|int1|address=10.6.0.10/24\nc|C\n-iface|int1|address=10.1.0.11/24\n-listen|udp|5001|start=auto\n"
             "[links]\na.int1|aws.us-east-1.intX\nc.int1|aws.us-east-1.intX\nb.int1|gcp.us-central1.intX\nvm.int1|aws.us-east-2.intX\n"
             "[egress]\naws.us-east-1|gcp.us-central1|0.09\naws.us-east-1|aws.us-east-1|0.02\naws.us-east-2|internet|0.08\n", "");
    begin(text);
    run_stream("x", 2000);
    CHECK(cost("aws.us-east-1", "gcp.us-central1").bytes == billed(1000000) &&
          same(cost("aws.us-east-1", "gcp.us-central1").cost, (double)billed(1000000) * 0.09 / 1e9));
    CHECK(!cost("aws.us-east-1", "aws.us-east-1").bytes && !cost("gcp.us-central1", "aws.us-east-1").priced);
    run_stream("y", 2000);
    CHECK(cost("aws.us-east-1", "aws.us-east-1").bytes >= billed(1000000)); /* and answers to its ping */
    CHECK(cost("aws.us-east-1", "aws.us-east-1").bytes < billed(1000000) + 500);
    left = 0;
    mcf_ip_header(p, t->ifaces[mcf_topology_region(t, "aws.us-east-2")].mac, mac, MCF_UDP, 0x0A020032, 0x01010101, 40);
    mcf_fabric_from_host(f, mcf_topology_find(t, "vm"), p, 74, now);
    CHECK(left == 1 && cost("aws.us-east-2", "internet").bytes == 60);
    mcf_book_clear(mcf_fabric_egress(f));
    CHECK(!cost("aws.us-east-2", "internet").bytes && cost("aws.us-east-2", "internet").price == 0.08);
}

int main(int argc, char **argv)
{
    t = malloc(sizeof *t);
    if (!t || argc < 2)
        return 1;
    test_cloud_prices(argv[1]);
    test_cloud();
    test_rules();
    test_losses();
    test_vm();
    mcf_fabric_free(f);
    test_reading();
    free(t);
    FINISH();
}
