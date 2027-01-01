/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "topology/topology.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/sha256.h"

const char *const mcf_flow_names[MCF_FLOW_TYPES] = {"udp", "icmp", "tcp"};
const char *const mcf_tcp_names[MCF_TCP_KINDS] = {"cubic", "reno", "tahoe"};
const char *const mcf_routing_names[MCF_ROUTINGS] = {"hops", "latency", "throughput", "manual"};
const char *const mcf_verdict_names[MCF_VERDICTS] = {"allow", "block", "reject"};

enum { MAX_FIELDS = 16, MAX_DELAY_US = 60000000 };

typedef struct {
    mcf_topology *t;
    int line, version;
    const char *folder; /* metrics files are relative to this */
    int metrics_line[MCF_MAX_DEVICES];
    int device_line[MCF_MAX_DEVICES], iface_line[MCF_MAX_IFACES], link_line[MCF_MAX_LINKS], stream_line[MCF_MAX_STREAMS];
} parser;

static int fail(parser *p, const char *format, ...)
{
    va_list args;
    int n = p->line ? snprintf(p->t->error, sizeof p->t->error, "line %d: ", p->line) : 0;
    va_start(args, format);
    vsnprintf(p->t->error + n, sizeof p->t->error - (size_t)n, format, args);
    va_end(args);
    return 0;
}

static int fail_at(parser *p, int line, const char *format, const char *a, const char *b)
{
    p->line = line;
    return fail(p, format, a, b);
}

void mcf_format_ip(char out[16], uint32_t ip)
{
    snprintf(out, 16, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
}

void mcf_format_subnet(char out[24], uint32_t network, uint32_t mask)
{
    char ip[16];
    int bits = 0;
    for (uint32_t m = mask; m; m <<= 1)
        bits++;
    mcf_format_ip(ip, network);
    snprintf(out, 24, mask ? "%s/%d" : "default", ip, bits);
}

static int parse_ip(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int i = 0; i < 4; i++) {
        unsigned n = 0;
        int digits = 0;
        for (; isdigit((unsigned char)*s) && digits < 4; s++, digits++)
            n = n * 10 + (unsigned)(*s - '0');
        if (!digits || digits > 3 || n > 255 || *s != (i < 3 ? '.' : '\0'))
            return 0;
        s++;
        ip = ip << 8 | n;
    }
    *out = ip;
    return 1;
}

static int valid_name(const char *s, size_t limit, int dots)
{
    size_t n = strlen(s);
    if (!n || n >= limit || !isalnum((unsigned char)s[0]) || s[n - 1] == '.')
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_' && !(dots && *s == '.'))
            return 0;
    return 1;
}

static int find_device(const mcf_topology *t, const char *name)
{
    for (int i = 0; i < t->device_count; i++)
        if (!strcmp(t->devices[i].name, name))
            return i;
    return -1;
}

static int find_iface(const mcf_topology *t, int device, const char *name)
{
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].device == device && !strcmp(t->ifaces[i].name, name))
            return i;
    return -1;
}

int mcf_topology_find(const mcf_topology *t, const char *name)
{
    char device[MCF_DEVICE_NAME + MCF_IFACE_NAME + 1];
    int d = find_device(t, name), only = -1;
    if (d >= 0) {
        for (int i = 0; i < t->iface_count; i++)
            if (t->ifaces[i].device == d && !t->ifaces[i].wildcard) {
                if (only >= 0)
                    return -1;
                only = i;
            }
        return only;
    }
    const char *dot = strrchr(name, '.');
    if (!dot || strlen(name) >= sizeof device)
        return -1;
    memcpy(device, name, (size_t)(dot - name));
    device[dot - name] = '\0';
    d = find_device(t, device);
    if (d >= 0)
        return find_iface(t, d, dot + 1);
    /* A VLAN of an interface, such as "r1.int1.10". */
    char *before = strrchr(device, '.');
    if (!before)
        return -1;
    *before = '\0';
    d = find_device(t, device);
    return d < 0 ? -1 : find_iface(t, d, name + (before - device) + 1);
}

int mcf_topology_peer(const mcf_topology *t, int iface)
{
    int link = t->ifaces[iface].link;
    if (link < 0)
        return -1;
    if (t->ifaces[iface].vlan)
        iface = t->ifaces[iface].parent;
    return t->links[link].a == iface ? t->links[link].b : t->links[link].a;
}

int mcf_is_router(const mcf_topology *t, int device)
{
    return t->devices[device].type == MCF_ROUTER || t->devices[device].type == MCF_BACKBONE;
}

int mcf_is_switch(const mcf_topology *t, int device)
{
    return t->devices[device].type == MCF_SWITCH || t->devices[device].type == MCF_REGION;
}

int mcf_topology_region(const mcf_topology *t, const char *name)
{
    int d = find_device(t, name);
    if (d < 0 || t->devices[d].type != MCF_REGION)
        return -1;
    return mcf_topology_peer(t, find_iface(t, d, "gateway"));
}

static int add_iface(parser *p, int device, const char *name)
{
    mcf_topology *t = p->t;
    if (t->iface_count == MCF_MAX_IFACES)
        return fail(p, "there are more than %d interfaces", MCF_MAX_IFACES) - 1;
    int i = t->iface_count++;
    mcf_iface *f = &t->ifaces[i];
    memset(f, 0, sizeof *f);
    f->device = device;
    f->link = -1;
    strcpy(f->name, name);
    p->iface_line[i] = p->line;
    return i;
}

/* Divides a line into fields, without its comment. */
static int split(char *line, char **field)
{
    int n = 0;
    line[strcspn(line, "#")] = '\0';
    for (char *s = line; s && n < MAX_FIELDS; n++) {
        char *next = strchr(s, '|');
        if (next)
            *next++ = '\0';
        while (isspace((unsigned char)*s))
            s++;
        char *end = s + strlen(s);
        while (end > s && isspace((unsigned char)end[-1]))
            *--end = '\0';
        field[n] = s;
        s = next;
    }
    return n == 1 && !field[0][0] ? 0 : n;
}

/* --- Devices ----------------------------------------------------------- */

static int parse_mac(const char *s, uint8_t mac[6])
{
    for (int i = 0; i < 6; i++) {
        if (!isxdigit((unsigned char)s[0]) || !isxdigit((unsigned char)s[1]) ||
            s[2] != (i < 5 ? ':' : '\0'))
            return 0;
        mac[i] = (uint8_t)strtoul((char[]){s[0], s[1], 0}, NULL, 16);
        s += 3;
    }
    return !(mac[0] & 1);
}

static int parse_address(parser *p, mcf_iface *f, const char *value)
{
    char ip[32];
    const char *slash = strchr(value, '/');
    char *end;
    if (slash && (size_t)(slash - value) < sizeof ip && isdigit((unsigned char)slash[1])) {
        memcpy(ip, value, (size_t)(slash - value));
        ip[slash - value] = '\0';
        unsigned long prefix = strtoul(slash + 1, &end, 10);
        if (parse_ip(ip, &f->address) && !*end && prefix >= 8 && prefix <= 30) {
            f->mask = 0xFFFFFFFFu << (32 - prefix);
            uint32_t host = f->address & ~f->mask;
            unsigned top = f->address >> 24;
            if (host == 0 || host == ~f->mask)
                return fail(p, "%s is the network or broadcast address of its subnet; "
                               "choose another", ip);
            if (top == 0 || top == 127 || top >= 224)
                return fail(p, "%s is not an address that devices can use", ip);
            return 1;
        }
    }
    return fail(p, "'%s' is not a valid address; write it like 192.168.0.1/24, with a "
                   "prefix from 8 to 30", value);
}

static int parse_address6(parser *p, mcf_iface *f, const char *value)
{
    mcf_ip6 net;
    if (!mcf_ip6_read_prefix(value, &f->address6, &f->bits6) || f->bits6 < 16 || f->bits6 > 126)
        return fail(p, "'%s' is not a valid IPv6 address; write it like fd00:1::1/64, with a prefix from 16 to 126", value);
    net = mcf_ip6_network(&f->address6, f->bits6);
    if (mcf_ip6_same(&net, &f->address6))
        return fail(p, "%s is the address of the network itself; choose another, such as one that ends in ::1", value);
    /* fc00::/7 is private, and 2000::/3 public. The rest has other uses. */
    if ((f->address6.b[0] & 0xFE) != 0xFC && (f->address6.b[0] & 0xE0) != 0x20)
        return fail(p, "%s is not an address that devices can use here; choose one that begins with fd, such as fd00:1::1/64", value);
    return 1;
}

static int parse_range(parser *p, mcf_iface *f, const char *value)
{
    char first[32];
    const char *dash = strchr(value, '-');
    if (dash && (size_t)(dash - value) < sizeof first) {
        memcpy(first, value, (size_t)(dash - value));
        first[dash - value] = '\0';
        if (parse_ip(first, &f->first) && parse_ip(dash + 1, &f->last) && f->first <= f->last)
            return 1;
    }
    return fail(p, "'%s' is not a valid range; write it like 192.168.0.100-192.168.0.200", value);
}

/* Settings of a router interface or a region. The MAC address is made from
 * 'full_name' unless one is given. */
static int parse_router_iface(parser *p, mcf_iface *f, const char *full_name, int region,
                              char **field, int count)
{
    int has_mac = 0;
    for (int k = 2; k < count; k++) {
        char *value = strchr(field[k], '=');
        if (!strcmp(field[k], "nat")) {
            f->nat = 1;
            continue;
        }
        if (value)
            *value++ = '\0';
        if (value && !strcmp(field[k], "address")) {
            if (!parse_address(p, f, value))
                return 0;
        } else if (value && !strcmp(field[k], "address6")) {
            if (!parse_address6(p, f, value))
                return 0;
        } else if (value && !strcmp(field[k], "range")) {
            if (!parse_range(p, f, value))
                return 0;
        } else if (value && !strcmp(field[k], "dhcp") &&
                   (!strcmp(value, "server") || !strcmp(value, "off"))) {
            f->dhcp = value[0] == 's';
        } else if (value && !strcmp(field[k], "mac")) {
            if (!parse_mac(value, f->mac))
                return fail(p, "'%s' is not a valid MAC address for a device", value);
            has_mac = 1;
        } else {
            return fail(p, "'%s%s%s' is not a valid interface setting", field[k],
                        value ? "=" : "", value ? value : "");
        }
    }
    if (region && !f->address)
        return fail(p, "a region needs 'address='");
    /* One without any settings can have VLANs, which are not known yet. */
    if (!region && !f->nat == !f->address && (f->nat || count > 2))
        return fail(p, "a router interface needs either 'address=' or 'nat'");
    if (f->bits6 && !f->address)
        return fail(p, "'address6=' needs 'address=' too, because IPv6 is used beside IPv4");
    if (!region && f->nat && (f->dhcp || f->first))
        return fail(p, "'nat' cannot be combined with DHCP settings");
    if (f->address && f->first) {
        uint32_t net = f->address & f->mask, end = net | ~f->mask;
        if (f->first <= net || f->last >= end)
            return fail(p, "the DHCP range is outside the interface's subnet");
        if (f->address >= f->first && f->address <= f->last)
            return fail(p, "the DHCP range contains the router's own address");
    } else if (f->dhcp) {
        /* The upper half of the subnet, or all of it if the router is there. */
        uint32_t net = f->address & f->mask, end = net | ~f->mask;
        f->first = net + (end - net + 1) / 2;
        f->last = end - 1;
        if (f->address == f->first)
            f->first++;
        else if (f->address > f->first)
            f->last = f->address - 1;
        if (f->first > f->last)
            return fail(p, "this subnet is too small for a default DHCP range; add 'range='");
    }
    if (!has_mac) {
        uint8_t hash[32];
        mcf_sha256(full_name, strlen(full_name), hash);
        memcpy(f->mac, "\x02\x4D\x43", 3);
        memcpy(f->mac + 3, hash, 3);
    }
    return 1;
}

/* A test host is simulated, so its address is in the file. */
static int parse_test_iface(parser *p, mcf_iface *f, const char *full_name, char **field, int count)
{
    uint8_t hash[32];
    for (int k = 2; k < count; k++) {
        if (!strncmp(field[k], "address=", 8)) {
            if (!parse_address(p, f, field[k] + 8))
                return 0;
        } else if (!strncmp(field[k], "address6=", 9)) {
            if (!parse_address6(p, f, field[k] + 9))
                return 0;
        } else if (!strncmp(field[k], "gateway6=", 9)) {
            if (!mcf_ip6_read(field[k] + 9, &f->gateway6) || mcf_ip6_is_none(&f->gateway6))
                return fail(p, "'%s' is not a valid IPv6 address", field[k] + 9);
        } else if (strncmp(field[k], "gateway=", 8) != 0) {
            return fail(p, "'%s' is not a setting for a test host", field[k]);
        } else if (!parse_ip(field[k] + 8, &f->gateway) || !f->gateway) {
            return fail(p, "'%s' is not a valid address", field[k] + 8);
        }
    }
    if (!f->address)
        return fail(p, "a test host needs an address, like address=192.168.0.10/24");
    if (f->gateway && ((f->gateway ^ f->address) & f->mask || f->gateway == f->address))
        return fail(p, "the gateway must be another address in the same subnet");
    if (!mcf_ip6_is_none(&f->gateway6) &&
        (!f->bits6 || !mcf_ip6_near(&f->gateway6, &f->address6, f->bits6) || mcf_ip6_same(&f->gateway6, &f->address6)))
        return fail(p, "the IPv6 gateway must be another address with the same prefix as 'address6='");
    mcf_sha256(full_name, strlen(full_name), hash);
    memcpy(f->mac, "\x02\x4D\x43", 3);
    memcpy(f->mac + 3, hash, 3);
    return 1;
}

/* --- VLANs -------------------------------------------------------------- */

static int read_vlan(const char *s)
{
    char *end;
    const long n = isdigit((unsigned char)*s) && *s != '0' ? strtol(s, &end, 10) : 0;
    return n >= 1 && n <= MCF_LAST_VLAN && !*end ? (int)n : 0;
}

static int find_vlan(const mcf_topology *t, int vlan)
{
    for (int i = 0; i < t->vlan_count; i++)
        if (t->vlans[i] == vlan)
            return i;
    return -1;
}

static int add_vlan(mcf_topology *t, int vlan)
{
    const int i = find_vlan(t, vlan);
    if (i >= 0 || t->vlan_count == MCF_MAX_VLANS)
        return i;
    t->vlans[t->vlan_count] = vlan;
    return t->vlan_count++;
}

int mcf_is_vlan_setting(const char *setting) { return !strncmp(setting, "vlan=", 5) || !strncmp(setting, "trunk=", 6); }

const char *mcf_vlan_read(mcf_topology *t, mcf_link *link, const char *setting)
{
    if (link->vlan || link->trunk)
        return "a link has either one 'vlan=' or one 'trunk='";
    if (setting[0] == 'v') {
        link->vlan = read_vlan(setting + 5);
        return !link->vlan ? "write a VLAN like vlan=10, with a number from 1 to 4094" :
               add_vlan(t, link->vlan) < 0 ? "there are more than 64 VLANs" : NULL;
    }
    if (!strcmp(setting + 6, "all")) {
        link->trunk = MCF_TRUNK_ALL;
        return NULL;
    }
    link->trunk = MCF_TRUNK_SOME;
    for (const char *s = setting + 6;; s++) {
        char number[8] = "";
        const size_t n = strcspn(s, ",");
        if (n < sizeof number)
            memcpy(number, s, n);
        const int vlan = read_vlan(number), i = vlan ? add_vlan(t, vlan) : 0;
        if (!vlan)
            return "write a trunk like trunk=all, or trunk=10,20 with the VLANs that it carries";
        if (i < 0)
            return "there are more than 64 VLANs";
        link->carried |= UINT64_C(1) << i;
        s += n;
        if (!*s)
            return NULL;
    }
}

void mcf_vlan_format(char *out, size_t size, const mcf_topology *t, const mcf_link *link)
{
    size_t n = (size_t)snprintf(out, size, link->trunk == MCF_TRUNK_ALL ? "trunk=all" : link->trunk ? "trunk=" : "");
    if (link->vlan)
        snprintf(out, size, "vlan=%d", link->vlan);
    for (int i = 0; link->trunk == MCF_TRUNK_SOME && i < t->vlan_count && n < size; i++)
        if (link->carried >> i & 1)
            n += (size_t)snprintf(out + n, size - n, "%s%d", out[n - 1] == '=' ? "" : ",", t->vlans[i]);
}

int mcf_link_carries(const mcf_topology *t, int link, int vlan)
{
    const mcf_link *l = &t->links[link];
    if (l->trunk == MCF_ACCESS)
        return vlan == (l->vlan ? l->vlan : 1);
    const int i = l->trunk == MCF_TRUNK_ALL ? 0 : find_vlan(t, vlan);
    return l->trunk == MCF_TRUNK_ALL || (i >= 0 && l->carried >> i & 1);
}

int mcf_vlan_iface(const mcf_topology *t, int iface, int vlan)
{
    if (vlan == 1)
        return iface;
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].vlan == vlan && t->ifaces[i].parent == iface)
            return i;
    return -1;
}

/* The LAN at one end of a link for this VLAN, which is number 'v' in the list, or -1. */
static int lan_at(const mcf_topology *t, int link, int iface, int v)
{
    const int d = t->ifaces[iface].device;
    if (mcf_is_switch(t, d))
        return t->lans[d][t->has_vlans[d] ? v : 0];
    const int i = t->links[link].trunk == MCF_ACCESS ? iface : mcf_vlan_iface(t, iface, t->vlans[v]);
    return i < 0 ? -1 : t->ifaces[i].lan;
}

int mcf_link_in_lan(const mcf_topology *t, int link, int lan)
{
    for (int v = 0; v < t->vlan_count; v++)
        if (mcf_link_carries(t, link, t->vlans[v]) &&
            (lan_at(t, link, t->links[link].a, v) == lan || lan_at(t, link, t->links[link].b, v) == lan))
            return 1;
    return 0;
}

static int parse_iface(parser *p, int device, char **field, int count)
{
    mcf_topology *t = p->t;
    size_t n;
    char *dot = count < 2 ? NULL : strchr(field[1], '.');
    int parent = -1, vlan = 0;
    if (dot && t->devices[device].type == MCF_ROUTER) { /* a VLAN of an interface */
        vlan = read_vlan(dot + 1);
        *dot = '\0';
        parent = find_iface(t, device, field[1]);
        *dot = '.';
        if (vlan < 2)
            return fail(p, "'%s' is not a VLAN of an interface; write it like int1.10, with a number from 2 to %d",
                        field[1], MCF_LAST_VLAN);
        if (parent < 0 || t->ifaces[parent].nat || strlen(field[1]) >= MCF_IFACE_NAME)
            return fail(p, "'%s' must come after the interface that it is a part of, which needs a cable", field[1]);
        if (add_vlan(t, vlan) < 0)
            return fail(p, "there are more than %d VLANs", MCF_MAX_VLANS);
        if (count < 3)
            return fail(p, "'%s' needs an address", field[1]);
    } else if (count < 2 || !valid_name(field[1], MCF_IFACE_NAME, 0)) {
        return fail(p, "an interface needs a name of up to %d letters and digits",
                    MCF_IFACE_NAME - 1);
    }
    if (find_iface(t, device, field[1]) >= 0)
        return fail(p, "'%s' already has an interface named '%s'", t->devices[device].name, field[1]);
    for (int k = 0; t->devices[device].type == MCF_TEST && k < t->iface_count; k++)
        if (t->ifaces[k].device == device)
            return fail(p, "a test host has only one interface");
    int i = add_iface(p, device, field[1]);
    if (i < 0)
        return 0;
    mcf_iface *f = &t->ifaces[i];
    f->vlan = vlan;
    f->parent = vlan ? parent : 0;
    n = strlen(f->name);
    if (t->devices[device].type == MCF_SWITCH && n > 1 && f->name[n - 1] == 'X')
        f->wildcard = 1;
    if (mcf_is_router(t, device) || t->devices[device].type == MCF_TEST) {
        char name[MCF_DEVICE_NAME + MCF_IFACE_NAME + 1];
        snprintf(name, sizeof name, "%s.%s", t->devices[device].name, f->name);
        if (t->devices[device].type == MCF_TEST)
            return parse_test_iface(p, f, name, field, count);
        if (!parse_router_iface(p, f, name, 0, field, count))
            return 0;
        return !f->vlan || !f->nat || fail(p, "a VLAN of an interface cannot provide internet access");
    }
    if (count > 2)
        return fail(p, "'%s' is not a setting for this kind of device", field[2]);
    return 1;
}

/* --- Links and reservations --------------------------------------------- */

/* Resolves an interface, creating the next port if it is a wildcard. */
static int link_end(parser *p, const char *name)
{
    mcf_topology *t = p->t;
    int i = strchr(name, '.') ? mcf_topology_find(t, name) : -1;
    if (i < 0)
        return fail(p, "there is no interface '%s'", name) - 1;
    if (t->ifaces[i].wildcard) {
        char next[MCF_IFACE_NAME + 12];
        int device = t->ifaces[i].device, prefix = (int)strlen(t->ifaces[i].name) - 1;
        for (int n = 1;; n++) {
            snprintf(next, sizeof next, "%.*s%d", prefix, t->ifaces[i].name, n);
            if (strlen(next) >= MCF_IFACE_NAME)
                return fail(p, "there are too many ports on '%s'", t->devices[device].name) - 1;
            if (find_iface(t, device, next) < 0)
                return add_iface(p, device, next);
        }
    }
    if (t->ifaces[i].vlan)
        return fail(p, "'%s' is a VLAN of an interface, which has the cable; link '%s.%s'", name, t->devices[t->ifaces[i].device].name,
                    t->ifaces[t->ifaces[i].parent].name) - 1;
    if (t->ifaces[i].link >= 0)
        return fail(p, "'%s' is already connected", name) - 1;
    if (t->ifaces[i].nat)
        return fail(p, "'%s' provides internet access, so it cannot be linked", name) - 1;
    return i;
}

/* Reads a number followed by one of the units, and scales it. */
static int with_unit(const char *s, const char *const units[], const double scales[], double *out)
{
    char *end;
    if (!isdigit((unsigned char)s[0]))
        return 0;
    double n = strtod(s, &end);
    for (int i = 0; units[i]; i++)
        if (!strcmp(end, units[i])) {
            *out = n * scales[i];
            return *out < 1e15;
        }
    return 0;
}

/* Reads "mtu=1400". */
static int parse_mtu(const char *setting, unsigned *mtu)
{
    unsigned value = 0;
    char rest;
    if (strncmp(setting, "mtu=", 4) != 0 || !isdigit((unsigned char)setting[4]) ||
        sscanf(setting + 4, "%5u%c", &value, &rest) != 1 || value < MCF_LOWEST_MTU || value > MCF_HIGHEST_MTU)
        return 0;
    *mtu = value;
    return 1;
}

unsigned mcf_settings_mtu(const mcf_link_settings *s) { return s->mtu ? s->mtu : MCF_MTU; }

int mcf_settings_apply(mcf_link_settings *s, const char *setting)
{
    static const char *const times[] = {"us", "ms", "s", NULL};
    static const double time_scale[] = {1, 1000, 1000000};
    static const char *const rates[] = {"kbps", "mbps", "gbps", NULL};
    static const double rate_scale[] = {1e3, 1e6, 1e9};
    static const char *const percent[] = {"%", NULL};
    static const double percent_scale[] = {0.01};
    const char *value = strchr(setting, '=');
    size_t n = value ? (size_t)(value - setting) : 0;
    double x = 0;
    if (!value++)
        return 0;
    if (n == 5 && !memcmp(setting, "delay", n)) {
        if (!with_unit(value, times, time_scale, &x) || x > MAX_DELAY_US)
            return 0;
        s->delay_us = (uint64_t)(x + 0.5);
    } else if (n == 3 && !memcmp(setting, "rtt", n)) {
        if (!with_unit(value, times, time_scale, &x) || x > 2 * MAX_DELAY_US)
            return 0;
        s->delay_us = (uint64_t)(x / 2 + 0.5);
    } else if (n == 6 && !memcmp(setting, "jitter", n)) {
        if (!with_unit(value, times, time_scale, &x) || x > MAX_DELAY_US)
            return 0;
        s->jitter_us = (uint64_t)(x + 0.5);
    } else if (n == 4 && !memcmp(setting, "loss", n)) {
        if (!with_unit(value, percent, percent_scale, &x) || x > 1)
            return 0;
        s->loss = x;
    } else if (n == 9 && !memcmp(setting, "bandwidth", n)) {
        if (strcmp(value, "unlimited") != 0 && (!with_unit(value, rates, rate_scale, &x) || x < 1000))
            return 0;
        s->bandwidth_bps = (uint64_t)(x + 0.5);
    } else if (n == 5 && !memcmp(setting, "queue", n)) {
        if (!with_unit(value, times, time_scale, &x) || x < 1 || x > MAX_DELAY_US)
            return 0;
        s->queue_us = (uint64_t)(x + 0.5);
    } else if (n == 3 && !memcmp(setting, "mtu", n)) {
        return parse_mtu(setting, &s->mtu);
    } else {
        return 0;
    }
    s->impaired = s->delay_us || s->jitter_us || s->bandwidth_bps || s->loss > 0;
    return 1;
}

void mcf_settings_format(char *out, size_t size, const mcf_link_settings *s)
{
    size_t n = 0;
    snprintf(out, size, "no impairment");
    if (s->delay_us)
        n += (size_t)snprintf(out + n, size - n, "delay=%gms ", (double)s->delay_us / 1000);
    if (s->jitter_us && n < size)
        n += (size_t)snprintf(out + n, size - n, "jitter=%gms ", (double)s->jitter_us / 1000);
    if (s->loss > 0 && n < size)
        n += (size_t)snprintf(out + n, size - n, "loss=%g%% ", s->loss * 100);
    if (s->bandwidth_bps && n < size)
        n += (size_t)snprintf(out + n, size - n, "bandwidth=%gmbps ", (double)s->bandwidth_bps / 1e6);
    if (s->queue_us && n < size)
        n += (size_t)snprintf(out + n, size - n, "queue=%gms ", (double)s->queue_us / 1000);
    if (mcf_settings_mtu(s) != MCF_MTU && n < size)
        n += (size_t)snprintf(out + n, size - n, "mtu=%u ", s->mtu);
    if (n && n < size)
        out[n - 1] = '\0';
}

/* Applies the settings that follow the two ends of a link or path. */
static int parse_settings(parser *p, mcf_link_settings *s, char **field, int count)
{
    int delays = 0;
    for (int i = 0; i < count; i++) {
        if (!strncmp(field[i], "mtu=", 4) && !parse_mtu(field[i], &s->mtu))
            return fail(p, "'%s' is not a valid MTU; write a number from %d to %d", field[i] + 4,
                        MCF_LOWEST_MTU, MCF_HIGHEST_MTU);
        if (!mcf_settings_apply(s, field[i]))
            return fail(p, "'%s' is not a valid link setting", field[i]);
        delays += !strncmp(field[i], "delay=", 6) || !strncmp(field[i], "rtt=", 4);
    }
    return delays < 2 || fail(p, "use only one of 'delay' and 'rtt'");
}

static int add_link(parser *p, int a, int b)
{
    mcf_topology *t = p->t;
    if (t->link_count == MCF_MAX_LINKS)
        return fail(p, "there are more than %d links", MCF_MAX_LINKS);
    mcf_link *link = &t->links[t->link_count];
    memset(link, 0, sizeof *link);
    link->a = a;
    link->b = b;
    p->link_line[t->link_count] = p->line;
    t->ifaces[a].link = t->ifaces[b].link = t->link_count++;
    return 1;
}

static int parse_link(parser *p, char **field, int count)
{
    int a, b;
    if (count < 2)
        return fail(p, "a link joins two interfaces, like client.int1|s1.int1");
    if ((a = link_end(p, field[0])) < 0 || (b = link_end(p, field[1])) < 0)
        return 0;
    if (a == b)
        return fail(p, "'%s' cannot be linked to itself", field[0]);
    if (!add_link(p, a, b))
        return 0;
    mcf_topology *t = p->t;
    mcf_link *link = &t->links[t->link_count - 1];
    int rest = 2;
    for (int k = 2; k < count; k++) {
        const char *wrong = mcf_is_vlan_setting(field[k]) ? mcf_vlan_read(t, link, field[k]) : NULL;
        if (wrong)
            return fail(p, "%s", wrong);
        if (!mcf_is_vlan_setting(field[k]))
            field[rest++] = field[k];
    }
    const mcf_device_type x = t->devices[t->ifaces[a].device].type, y = t->devices[t->ifaces[b].device].type;
    const int switches = (x == MCF_SWITCH) + (y == MCF_SWITCH);
    if (link->vlan && !switches)
        return fail(p, "'vlan=' is for a link to a switch");
    if (link->trunk && (x == MCF_TEST || y == MCF_TEST || x == MCF_REGION || y == MCF_REGION))
        return fail(p, "a test host or region cannot use a trunk; write 'vlan=' with the VLAN that it belongs to");
    if (link->trunk && !switches && (x != MCF_ROUTER || y != MCF_ROUTER))
        return fail(p, "a trunk joins switches and routers, or a switch and a host");
    return parse_settings(p, &link->settings, field + 2, rest - 2);
}

/* --- Backbones ------------------------------------------------------------- */

static int add_device(parser *p, mcf_device_type type, const char *name, const char *label);

static int parse_region(parser *p, int backbone, char **field, int count)
{
    mcf_topology *t = p->t;
    char name[MCF_IFACE_NAME];
    int region, up, down;
    if (count < 2)
        return fail(p, "write a region like -region|aws.us-east-1|address=10.1.0.1/24|dhcp=server");
    if (t->region_count == MCF_MAX_REGIONS)
        return fail(p, "there are more than %d regions", MCF_MAX_REGIONS);
    snprintf(name, sizeof name, "r%d", t->region_count + 1);
    if ((region = add_device(p, MCF_REGION, field[1], field[1])) < 0 ||
        (up = add_iface(p, region, "gateway")) < 0 || (down = add_iface(p, region, "intX")) < 0)
        return 0;
    t->ifaces[down].wildcard = 1;
    if ((down = add_iface(p, backbone, name)) < 0)
        return 0;
    t->ifaces[down].region = t->region_count++;
    return parse_router_iface(p, &t->ifaces[down], field[1], 1, field, count) &&
           add_link(p, down, up);
}

/* The backbone's interface for one of its own regions. */
static int own_region(parser *p, int backbone, const char *name)
{
    int i = mcf_topology_region(p->t, name);
    if (i < 0 || p->t->ifaces[i].device != backbone)
        return fail(p, "there is no region '%s' in '%s'", name, p->t->devices[backbone].name) - 1;
    return i;
}

/* In both directions, or only in the first. */
static int parse_path(parser *p, int backbone, char **field, int count, int both)
{
    mcf_topology *t = p->t;
    int a, b;
    if (count < 4)
        return fail(p, "write a path like %s|aws.us-east-1|gcp.us-east1|delay=20ms", field[0]);
    if ((a = own_region(p, backbone, field[1])) < 0 || (b = own_region(p, backbone, field[2])) < 0)
        return 0;
    if (a == b)
        return fail(p, "a path needs two different regions");
    a = t->ifaces[a].region;
    b = t->ifaces[b].region;
    mcf_region_path *ends[2] = {&t->paths[a][b], &t->paths[b][a]};
    for (int k = 0; k < 1 + both; k++) {
        if (!parse_settings(p, &ends[k]->settings, field + 3, count - 3))
            return 0;
        for (int i = 3; i < count; i++) {
            ends[k]->has_delay |= field[i][0] == 'd' || field[i][0] == 'r';
            ends[k]->has_bandwidth |= field[i][0] == 'b';
        }
    }
    return 1;
}

/* Finds "name=number" among comma-separated values. */
static int metric(const char *s, const char *name, double *out)
{
    size_t n = strlen(name);
    while (s) {
        char *end;
        if (!strncmp(s, name, n) && s[n] == '=') {
            s += n + 1;
            if (!isdigit((unsigned char)*s))
                return 0;
            *out = strtod(s, &end);
            return *out < 1e12 && (*end == ',' || *end == '\0' || isspace((unsigned char)*end));
        }
        s = strchr(s, ',');
        if (s)
            s++;
    }
    return 0;
}

static int read_metrics(parser *p, FILE *f, const char *name, int backbone, double delay_us,
                        double bandwidth_bps)
{
    mcf_topology *t = p->t;
    char line[1024], *field[MAX_FIELDS + 1];
    int edges = 0, number = 0;
    while (fgets(line, sizeof line, f)) {
        double delay, bandwidth;
        number++;
        int count = split(line, field);
        if (count == 1 && field[0][0] == '[')
            edges = !strcmp(field[0], "[edges]");
        if (!edges || count < 2)
            continue;
        int a = mcf_topology_region(t, field[0]), b = mcf_topology_region(t, field[1]);
        if (a < 0 || b < 0 || a == b || t->ifaces[a].device != backbone ||
            t->ifaces[b].device != backbone)
            continue;
        if (count != 3 || !metric(field[2], "delay", &delay) ||
            !metric(field[2], "bandwidth", &bandwidth))
            return fail(p, "line %d of %s needs a valid delay and bandwidth", number, name);
        delay = delay * delay_us + 0.5;
        bandwidth = bandwidth * bandwidth_bps + 0.5;
        if (delay > MAX_DELAY_US || bandwidth < 1000 || bandwidth > 1e15)
            return fail(p, "line %d of %s has a delay or bandwidth that is out of range", number, name);
        mcf_region_path *path = &t->paths[t->ifaces[a].region][t->ifaces[b].region];
        path->settings.delay_us = (uint64_t)delay;
        path->settings.bandwidth_bps = (uint64_t)bandwidth;
        path->settings.impaired = 1;
        path->has_delay = path->has_bandwidth = 1;
    }
    return 1;
}

static int parse_metrics(parser *p, int backbone, char **field, int count)
{
    mcf_topology *t = p->t;
    double delay = 0, bandwidth = 0;
    int absolute, ok = 1;
    if (count == 4)
        for (int i = 2; i < 4; i++) {
            if (!strcmp(field[i], "delay=rtt-ms"))
                delay = 500;
            else if (!strcmp(field[i], "delay=oneway-ms"))
                delay = 1000;
            else if (!strcmp(field[i], "bandwidth=kbps"))
                bandwidth = 1e3;
            else if (!strcmp(field[i], "bandwidth=mbps"))
                bandwidth = 1e6;
            else if (!strcmp(field[i], "bandwidth=gbps"))
                bandwidth = 1e9;
        }
    if (delay <= 0 || bandwidth <= 0)
        return fail(p, "write metrics like -metrics|file.metrics|delay=rtt-ms|bandwidth=kbps");
    if (p->metrics_line[backbone])
        return fail(p, "'%s' already has a metrics file", t->devices[backbone].name);
    if (t->metrics_count == MCF_MAX_METRICS)
        return fail(p, "there are more than %d metrics files", MCF_MAX_METRICS);
    p->metrics_line[backbone] = p->line;
    absolute = field[1][0] == '/' || field[1][0] == '\\' || (field[1][0] && field[1][1] == ':');
    char *path = t->metrics[t->metrics_count++];
    if (snprintf(path, sizeof t->metrics[0], "%s%s", absolute ? "" : p->folder, field[1]) >=
        (int)sizeof t->metrics[0])
        return fail(p, "the path of the metrics file is too long");
    FILE *f = fopen(path, "rb");
    if (!f)
        return fail(p, "the metrics file '%s' cannot be opened", path);
    ok = read_metrics(p, f, field[1], backbone, delay, bandwidth);
    fclose(f);
    return ok;
}

/* --- Prices of a cloud ------------------------------------------------------------ */

/* An egress file has the prices for one cloud. Its [region|...] sections say what
 * traffic from there costs: to the "internet", which is also the price to other clouds;
 * "intra-region"; "inter-region", to the other regions of this cloud; to an "area" of it,
 * which goes before that; or to one "region", which goes before all. */
typedef struct { char area[MCF_DEVICE_NAME], region[MCF_DEVICE_NAME]; } area_member;
typedef struct { char from[MCF_DEVICE_NAME], kind[16], to[MCF_DEVICE_NAME]; double price; } price_rule;
typedef struct {
    char cloud[MCF_DEVICE_NAME];
    double size; /* that prices are for */
    area_member *members;
    price_rule *rules;
    int member_count, rule_count, member_limit, rule_limit;
} price_book;

static void *grow(void *all, int count, int *limit, size_t size)
{
    if (count < *limit)
        return all;
    *limit = *limit ? *limit * 2 : 256;
    return realloc(all, (size_t)*limit * size);
}

static int read_prices(parser *p, FILE *f, const char *name, price_book *b)
{
    static const char *const units[] = {"m", "g", "t", NULL};
    static const double scale[] = {1e6, 1e9, 1e12};
    char line[1024], *field[MAX_FIELDS + 1], kind[8] = "", what[MCF_DEVICE_NAME] = "";
    int number = 0;
    b->size = 1e12;
    while (fgets(line, sizeof line, f)) {
        const char *const start = !number ? "\xEF\xBB\xBF" : "";
        number++;
        char *s = *start && !strncmp(line, start, 3) ? line + 3 : line;
        const int count = s[0] == ';' ? 0 : split(s, field);
        if (!count)
            continue;
        if (field[0][0] == '[') {
            char *last = field[count - 1];
            const size_t n = strlen(last);
            if (count > 2 || last[n - 1] != ']')
                return fail(p, "line %d of %s is not a valid section", number, name);
            last[n - 1] = '\0';
            snprintf(kind, sizeof kind, "%s", field[0] + 1);
            snprintf(what, sizeof what, "%s", count > 1 ? field[1] : "");
            if (strcmp(kind, count > 1 ? "area" : "global") != 0 && (count < 2 || strcmp(kind, "region") != 0))
                return fail(p, "line %d of %s: write [global], [area|NAME] or [region|NAME]", number, name);
        } else if (!strcmp(kind, "global")) {
            if (!strncmp(field[0], "cloud=", 6))
                snprintf(b->cloud, sizeof b->cloud, "%s", field[0] + 6);
            else if (!strncmp(field[0], "datasize=", 9)) {
                for (char *c = field[0]; *c; c++)
                    *c = (char)tolower((unsigned char)*c);
                if (!with_unit(field[0] + 9, units, scale, &b->size) || b->size <= 0)
                    return fail(p, "line %d of %s: write a size like datasize=1000G", number, name);
            } else if (!strncmp(field[0], "currency=", 9)) {
                if (strcmp(field[0] + 9, p->t->currency) != 0)
                    return fail(p, "%s has prices in %s, but this network counts in %s; write currency=%s in [global]", name,
                                field[0] + 9, p->t->currency, field[0] + 9);
            } else if (!strncmp(field[0], "free=", 5)) {
                return fail(p, "line %d of %s: free amounts are not supported yet", number, name);
            }
        } else if (!strcmp(kind, "area") && count == 1) {
            area_member *all = grow(b->members, b->member_count, &b->member_limit, sizeof *all);
            if (!all)
                return fail(p, "there is not enough memory for %s", name);
            b->members = all;
            snprintf(all[b->member_count].area, sizeof all->area, "%s", what);
            snprintf(all[b->member_count++].region, sizeof all->region, "%s", field[0]);
        } else if (!strcmp(kind, "region")) {
            const int named = !strcmp(field[0], "area") || !strcmp(field[0], "region");
            char *end = NULL;
            price_rule *all = grow(b->rules, b->rule_count, &b->rule_limit, sizeof *all);
            if (!all)
                return fail(p, "there is not enough memory for %s", name);
            b->rules = all;
            price_rule *r = &all[b->rule_count++];
            if (count > 2 + named)
                return fail(p, "line %d of %s: prices that change with the amount are not supported yet", number, name);
            if (count < 2 + named || (!named && strcmp(field[0], "internet") != 0 && strcmp(field[0], "inter-region") != 0 &&
                                      strcmp(field[0], "intra-region") != 0))
                return fail(p, "line %d of %s: write a price like internet|90, inter-region|20, area|europe|50 or region|us-east-1|10",
                            number, name);
            r->price = isdigit((unsigned char)field[count - 1][0]) ? strtod(field[count - 1], &end) : -1;
            if (r->price < 0 || *end)
                return fail(p, "line %d of %s has a price that is not a number", number, name);
            snprintf(r->from, sizeof r->from, "%s", what);
            snprintf(r->kind, sizeof r->kind, "%s", field[0]);
            snprintf(r->to, sizeof r->to, "%s", named ? field[1] : "");
        } else {
            return fail(p, "line %d of %s does not belong there", number, name);
        }
    }
    return b->cloud[0] || fail(p, "%s does not say which cloud it is for, like cloud=aws", name);
}

/* The last price of this kind from a region, or -1. */
static double find_price(const price_book *b, const char *from, const char *kind, const char *to)
{
    for (int i = b->rule_count - 1; i >= 0; i--)
        if (!strcmp(b->rules[i].from, from) && !strcmp(b->rules[i].kind, kind) && !strcmp(b->rules[i].to, to))
            return b->rules[i].price;
    return -1;
}

/* From a region to another of the same cloud, or to itself. */
static double price_within(const price_book *b, const char *from, const char *to)
{
    const int same = !strcmp(from, to);
    double price = find_price(b, from, "internet", ""), found = find_price(b, from, "inter-region", "");
    if (same && find_price(b, from, "intra-region", "") >= 0)
        return find_price(b, from, "intra-region", "");
    price = found >= 0 ? found : price;
    if (same && found >= 0)
        return price;
    for (int i = 0; i < b->member_count; i++) /* the last area that has a price */
        if (!strcmp(b->members[i].region, to) && (found = find_price(b, from, "area", b->members[i].area)) >= 0)
            price = found;
    if (!same && (found = find_price(b, from, "region", to)) >= 0)
        price = found;
    return price;
}

static void set_price(mcf_region_path *path, double price, double size)
{
    path->price = price * 1e9 / size;
    path->has_price = 1;
}

static int apply_prices(parser *p, int backbone, const char *file, const price_book *b)
{
    mcf_topology *t = p->t;
    const size_t n = strlen(b->cloud);
    int used = 0;
    for (int a = 0; a < t->iface_count; a++) {
        const mcf_iface *x = &t->ifaces[a];
        if (x->device != backbone)
            continue;
        const char *from = t->devices[t->ifaces[mcf_topology_peer(t, a)].device].name;
        if (strncmp(from, b->cloud, n) != 0 || from[n] != '.')
            continue;
        const double internet = find_price(b, from + n + 1, "internet", "");
        if (internet < 0)
            return fail(p, "%s has no price from '%s' to the internet, which every region needs", file, from);
        if (t->internet[x->region].has_price)
            return fail(p, "'%s' already has prices from another file", from);
        used = 1;
        set_price(&t->internet[x->region], internet, b->size);
        for (int k = 0; k < t->iface_count; k++) {
            if (t->ifaces[k].device != backbone)
                continue;
            const char *to = t->devices[t->ifaces[mcf_topology_peer(t, k)].device].name;
            const int own = !strncmp(to, b->cloud, n) && to[n] == '.';
            set_price(&t->paths[x->region][t->ifaces[k].region], own ? price_within(b, from + n + 1, to + n + 1) : internet, b->size);
        }
    }
    return used || fail(p, "%s has the prices of '%s', but there is no region of that here", file, b->cloud);
}

static int parse_prices(parser *p, int backbone, char **field, int count)
{
    mcf_topology *t = p->t;
    price_book b = {0};
    if (count != 2)
        return fail(p, "write the prices of a cloud like -egress|aws.egress");
    if (t->prices_count == MCF_MAX_PRICES)
        return fail(p, "there are more than %d egress files", MCF_MAX_PRICES);
    const int absolute = field[1][0] == '/' || field[1][0] == '\\' || (field[1][0] && field[1][1] == ':');
    char *path = t->prices[t->prices_count++];
    if (snprintf(path, sizeof t->prices[0], "%s%s", absolute ? "" : p->folder, field[1]) >= (int)sizeof t->prices[0])
        return fail(p, "the path of the egress file is too long");
    FILE *f = fopen(path, "rb");
    if (!f)
        return fail(p, "the egress file '%s' cannot be opened", path);
    const int ok = read_prices(p, f, field[1], &b) && apply_prices(p, backbone, field[1], &b);
    fclose(f);
    free(b.members);
    free(b.rules);
    return ok;
}

mcf_region_path *mcf_region_price(mcf_topology *t, const char *from, const char *to)
{
    const int a = mcf_topology_region(t, from), b = mcf_topology_region(t, to);
    if (a < 0 || (b < 0 && strcmp(to, "internet") != 0) || (b >= 0 && t->ifaces[a].device != t->ifaces[b].device))
        return NULL;
    return b < 0 ? &t->internet[t->ifaces[a].region] : &t->paths[t->ifaces[a].region][t->ifaces[b].region];
}

/* Every pair must be known, so that a misspelled region is not simply fast. */
static int check_metrics(parser *p)
{
    mcf_topology *t = p->t;
    for (int a = 0; a < t->iface_count; a++)
        for (int b = 0; b < t->iface_count; b++) {
            const mcf_iface *x = &t->ifaces[a], *y = &t->ifaces[b];
            if (a == b || x->device != y->device || !p->metrics_line[x->device])
                continue;
            const mcf_region_path *path = &t->paths[x->region][y->region];
            if (!path->has_delay || !path->has_bandwidth)
                return fail_at(p, p->metrics_line[x->device],
                               "the metrics file has no entry from '%s' to '%s'; check the "
                               "names, or add a -path line with a delay and bandwidth",
                               t->devices[t->ifaces[mcf_topology_peer(t, a)].device].name,
                               t->devices[t->ifaces[mcf_topology_peer(t, b)].device].name);
        }
    return 1;
}

static int parse_reservation(parser *p, int router, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->reservation_count == MCF_MAX_RESERVATIONS)
        return fail(p, "there are more than %d reservations", MCF_MAX_RESERVATIONS);
    mcf_reservation *r = &t->reservations[t->reservation_count];
    if (count != 3 || !parse_ip(field[2], &r->address))
        return fail(p, "write a reservation like -reserve|server.int1|192.168.0.10");
    r->router = router;
    r->host_iface = mcf_topology_find(t, field[1]);
    if (r->host_iface < 0 || t->devices[t->ifaces[r->host_iface].device].type != MCF_HOST)
        return fail(p, "there is no host interface '%s'", field[1]);
    r->router_iface = -1;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *f = &t->ifaces[i];
        if (f->device == router && f->address && !((f->address ^ r->address) & f->mask))
            r->router_iface = i;
    }
    if (r->router_iface < 0 || !t->ifaces[r->router_iface].dhcp)
        return fail(p, "%s is not in a subnet where '%s' runs DHCP", field[2],
                    t->devices[router].name);
    const mcf_iface *f = &t->ifaces[r->router_iface];
    if (r->address >= f->first && r->address <= f->last)
        return fail(p, "%s is inside the DHCP range; reserve an address outside it", field[2]);
    if (r->address == f->address || r->address == (f->address & f->mask) ||
        r->address == (f->address | ~f->mask))
        return fail(p, "%s cannot be given to a host", field[2]);
    for (int i = 0; i < t->reservation_count; i++)
        if (t->reservations[i].address == r->address ||
            t->reservations[i].host_iface == r->host_iface)
            return fail(p, "this address or host already has a reservation");
    /* Checked against the wiring once the links are known. */
    p->t->reservation_count++;
    return 1;
}

/* --- Traffic ---------------------------------------------------------------- */

static int read_port(const char *s, unsigned *port)
{
    char rest;
    return isdigit((unsigned char)s[0]) && sscanf(s, "%5u%c", port, &rest) == 1 && *port >= 1 && *port <= 65535;
}

const char *mcf_flow_read(mcf_flow *s, char **field, int count)
{
    static const char *const rates[] = {"kbps", "mbps", "gbps", NULL}, *const sizes[] = {"kb", "mb", "gb", "tb", NULL};
    static const double scale[] = {1e3, 1e6, 1e9, 1e12};
    double x;
    char rest;
    s->port = MCF_TRAFFIC_PORT;
    s->rate_bps = 1000000;
    if (count < 3 || strlen(field[1]) >= sizeof s->to)
        return "write a stream like -send|web|sink|udp|rate=5mbps|port=5001";
    if (!valid_name(field[0], sizeof s->name, 1))
        return "the name of a stream can have up to 23 letters, digits, dots and hyphens";
    strcpy(s->name, field[0]);
    strcpy(s->to, field[1]);
    int type = 0;
    while (type < MCF_FLOW_TYPES && strcmp(field[2], mcf_flow_names[type]) != 0)
        type++;
    if (type == MCF_FLOW_TYPES)
        return "a stream is 'udp', 'tcp' or 'icmp'";
    s->type = (mcf_flow_type)type;
    s->six = strchr(s->to, ':') != NULL;
    if (s->type == MCF_FLOW_TCP)
        s->rate_bps = 0;
    for (int i = 3; i < count; i++) {
        const char *value = strchr(field[i], '=');
        const size_t n = value ? (size_t)(value++ - field[i]) : 0;
        if (n == 4 && !strncmp(field[i], "rate", n)) {
            if (!with_unit(value, rates, scale, &x) || x < 1000 || x > 1e10)
                return "the rate of a stream must be from 1kbps to 10gbps";
            s->rate_bps = (uint64_t)(x + 0.5);
        } else if (n == 5 && !strncmp(field[i], "total", n)) {
            if (!with_unit(value, sizes, scale, &x) || x < 1000)
                return "write the total like total=100mb";
            s->total = (uint64_t)(x + 0.5);
        } else if (n == 4 && !strncmp(field[i], "size", n)) {
            if (!isdigit((unsigned char)*value) || sscanf(value, "%5u%c", &s->size, &rest) != 1 || s->size < MCF_LOWEST_SIZE ||
                s->size > MCF_HIGHEST_MTU)
                return "the size of packets must be from 64 to 9000 bytes";
        } else if (s->type == MCF_FLOW_TCP && n == 2 && !strncmp(field[i], "cc", n)) {
            int k = 0;
            while (k < MCF_TCP_KINDS && strcmp(value, mcf_tcp_names[k]) != 0)
                k++;
            if (k == MCF_TCP_KINDS)
                return "write how TCP avoids congestion as cc=cubic, cc=reno or cc=tahoe";
            s->tcp = (mcf_tcp_kind)k;
        } else if (s->type != MCF_FLOW_ICMP && ((n == 4 && !strncmp(field[i], "port", n)) || (n == 9 && !strncmp(field[i], "from-port", n)))) {
            if (!read_port(value, n == 4 ? &s->port : &s->from_port))
                return "a port must be from 1 to 65535";
        } else if (!strcmp(field[i], "start=auto")) {
            s->at_start = 1;
        } else if (n == 2 && !strncmp(field[i], "ip", n)) {
            uint32_t ip;
            if (strcmp(value, "4") != 0 && strcmp(value, "6") != 0)
                return "write which kind of IP a stream uses as ip=4 or ip=6";
            if (value[0] == '6' ? parse_ip(s->to, &ip) : strchr(s->to, ':') != NULL)
                return "this address is of the other kind of IP";
            s->six = value[0] == '6';
        } else {
            return "a stream has only these settings: ip, rate, total, size and start=auto; with UDP and TCP port and from-port; and with TCP cc";
        }
    }
    if (s->six && s->size && s->size < MCF_LOWEST_SIZE6)
        return "the size of IPv6 packets must be from 84 to 9000 bytes";
    return NULL;
}

void mcf_flow_format(char *out, size_t size, const mcf_flow *s)
{
    size_t n = (size_t)snprintf(out, size, "%s", mcf_flow_names[s->type]);
    if (s->six && n < size)
        n += (size_t)snprintf(out + n, size - n, " ip=6");
    if (s->type == MCF_FLOW_TCP && n < size)
        n += (size_t)snprintf(out + n, size - n, " cc=%s", mcf_tcp_names[s->tcp]);
    if (s->rate_bps && n < size)
        n += (size_t)snprintf(out + n, size - n, " rate=%.10g%s", (double)s->rate_bps / (s->rate_bps < 1000000 ? 1e3 : 1e6),
                              s->rate_bps < 1000000 ? "kbps" : "mbps");
    if (s->type != MCF_FLOW_ICMP && n < size)
        n += (size_t)snprintf(out + n, size - n, " port=%u", s->port);
    if (s->type != MCF_FLOW_ICMP && s->from_port && n < size)
        n += (size_t)snprintf(out + n, size - n, " from-port=%u", s->from_port);
    if (s->size && n < size)
        n += (size_t)snprintf(out + n, size - n, " size=%u", s->size);
    if (s->total && n < size)
        n += (size_t)snprintf(out + n, size - n, " total=%.10gmb", (double)s->total / 1e6);
    if (s->at_start && n < size)
        snprintf(out + n, size - n, " start=auto");
}

const char *mcf_listener_read(mcf_listener *l, char **field, int count)
{
    if (count < 2 || count > 3 || (strcmp(field[0], "udp") != 0 && strcmp(field[0], "tcp") != 0) || (count == 3 && strcmp(field[2], "start=auto") != 0))
        return "write a listener like -listen|tcp|5001 or -listen|udp|5001, with start=auto after it if it should start with the network";
    if (!read_port(field[1], &l->port))
        return "a port must be from 1 to 65535";
    l->tcp = field[0][0] == 't';
    l->at_start = count == 3;
    return NULL;
}

const char *mcf_forward_read(mcf_forward *w, char **field, int count)
{
    if (count != 4 || (strcmp(field[0], "udp") != 0 && strcmp(field[0], "tcp") != 0) || strlen(field[2]) >= sizeof w->to)
        return "write a forwarded port like -forward|tcp|8080|server|80";
    if (!read_port(field[1], &w->port) || !read_port(field[3], &w->to_port))
        return "a port must be from 1 to 65535";
    w->tcp = field[0][0] == 't';
    strcpy(w->to, field[2]);
    return NULL;
}

static int parse_forward(parser *p, int device, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->forward_count == MCF_MAX_FORWARDS)
        return fail(p, "there are more than %d forwarded ports", MCF_MAX_FORWARDS);
    mcf_forward *w = &t->forwards[t->forward_count];
    w->device = device;
    const char *wrong = mcf_forward_read(w, field + 1, count - 1);
    if (!wrong)
        wrong = mcf_forward_problem(t, w);
    if (wrong)
        return fail(p, "%s", wrong);
    for (int i = 0; i < t->forward_count; i++)
        if (t->forwards[i].device == device && t->forwards[i].port == w->port && t->forwards[i].tcp == w->tcp)
            return fail(p, "'%s' already forwards port %u", t->devices[device].name, w->port);
    for (int i = 0; i < t->listener_count; i++)
        if (t->listeners[i].device == device && t->listeners[i].port == w->port && t->listeners[i].tcp == w->tcp)
            return fail(p, "'%s' already listens at port %u, so it cannot forward that", t->devices[device].name, w->port);
    t->forward_count++;
    return 1;
}

static int parse_stream(parser *p, int device, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->stream_count == MCF_MAX_STREAMS)
        return fail(p, "there are more than %d streams", MCF_MAX_STREAMS);
    mcf_flow *s = &t->streams[t->stream_count];
    const char *wrong = mcf_flow_read(s, field + 1, count - 1);
    if (wrong)
        return fail(p, "%s", wrong);
    s->device = device;
    for (int i = 0; i < t->stream_count; i++)
        if (t->streams[i].device == device && !strcmp(t->streams[i].name, s->name))
            return fail(p, "'%s' already has a stream named '%s'", t->devices[device].name, s->name);
    p->stream_line[t->stream_count++] = p->line;
    return 1;
}

static int parse_listener(parser *p, int device, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->listener_count == MCF_MAX_LISTENERS)
        return fail(p, "there are more than %d listeners", MCF_MAX_LISTENERS);
    mcf_listener *l = &t->listeners[t->listener_count];
    const char *wrong = mcf_listener_read(l, field + 1, count - 1);
    if (wrong)
        return fail(p, "%s", wrong);
    l->device = device;
    for (int i = 0; i < t->listener_count; i++)
        if (t->listeners[i].device == device && t->listeners[i].port == l->port && t->listeners[i].tcp == l->tcp)
            return fail(p, "'%s' already listens at port %u", t->devices[device].name, l->port);
    t->listener_count++;
    return 1;
}

/* --- Whole file ------------------------------------------------------------ */

static int add_device(parser *p, mcf_device_type type, const char *name, const char *label)
{
    mcf_topology *t = p->t;
    if (!valid_name(name, MCF_DEVICE_NAME, 1))
        return fail(p, "'%s' is not a valid device; write name|Description, with a name of up "
                       "to %d letters, digits, dots and hyphens", name, MCF_DEVICE_NAME - 1) - 1;
    /* Names become file names, which ignore case on Windows. */
    for (int i = 0; i < t->device_count; i++) {
        const char *a = t->devices[i].name, *b = name;
        while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b))
            a++, b++;
        if (!*a && !*b)
            return fail(p, "there is already a device named '%s'", t->devices[i].name) - 1;
    }
    if (t->device_count == MCF_MAX_DEVICES)
        return fail(p, "there are more than %d devices", MCF_MAX_DEVICES) - 1;
    int d = t->device_count++;
    t->devices[d].type = type;
    strcpy(t->devices[d].name, name);
    snprintf(t->devices[d].label, sizeof t->devices[d].label, "%.80s", label);
    p->device_line[d] = p->line;
    return d;
}

/* Where a device is drawn. This has no effect on the network. */
static int parse_layout(parser *p, char **field, int count)
{
    int d = find_device(p->t, field[0]);
    char *end[2] = {NULL, NULL};
    long at[2] = {-1, -1};
    if (d < 0)
        return fail(p, "there is no device '%s'", field[0]);
    for (int i = 0; count == 3 && i < 2; i++)
        at[i] = strtol(field[i + 1], &end[i], 10);
    for (int i = 0; i < 2; i++)
        if (!end[i] || end[i] == field[i + 1] || *end[i] || at[i] < 0 || at[i] > 100000)
            return fail(p, "write a place like r1|300|120, with whole numbers");
    p->t->devices[d].placed = 1;
    p->t->devices[d].x = (int)at[0];
    p->t->devices[d].y = (int)at[1];
    return 1;
}

/* Links and reservations can name devices that come later in the file, so
 * the first pass reads devices, the second links and metrics, and the third
 * reservations and paths. */
static int parse_egress(parser *p, char **field, int count);
static int parse_event(parser *p, char **field, int count);
static int parse_route(parser *p, int router, char **field, int count);
static int parse_rule(parser *p, int router, char **field, int count);

static int parse_line(parser *p, int pass, char *section, int *device, char *line)
{
    static const char *const kinds[] = {"routers", "switches", "hosts", "backbones", "test-hosts",
                                         "echo-hosts", "traffic-hosts", /* what they were called before */
                                         "clouds"}; /* another name for backbones */
    static const mcf_device_type types[] = {MCF_ROUTER, MCF_SWITCH, MCF_HOST, MCF_BACKBONE, MCF_TEST, MCF_TEST, MCF_TEST,
                                            MCF_BACKBONE};
    enum { KINDS = sizeof kinds / sizeof *kinds };
    mcf_topology *t = p->t;
    char *field[MAX_FIELDS + 1];
    int count = split(line, field), type = -1;
    if (!count)
        return 1;
    if (field[0][0] == '[') {
        size_t n = strlen(field[0]);
        *device = -1;
        if (count > 1 || field[0][n - 1] != ']' || n > 20)
            return fail(p, "'%s' is not a valid section", field[0]);
        memcpy(section, field[0] + 1, n - 2);
        section[n - 2] = '\0';
        for (int i = 0; i < KINDS; i++)
            if (!strcmp(section, kinds[i]))
                return 1;
        if (strcmp(section, "global") != 0 && strcmp(section, "links") != 0 &&
            strcmp(section, "layout") != 0 && strcmp(section, "egress") != 0 && strcmp(section, "events") != 0)
            return fail(p, "there is no section called '%s'", section);
        return 1;
    }
    if (!section[0])
        return fail(p, "a section such as [global] must come first");
    if (!strcmp(section, "global")) {
        if (pass != 0)
            return 1;
        if (count == 1 && !strncmp(field[0], "name=", 5)) {
            snprintf(t->name, sizeof t->name, "%.80s", field[0] + 5);
            return 1;
        }
        if (count == 1 && !strncmp(field[0], "version=", 8)) {
            if (strcmp(field[0] + 8, "1") != 0)
                return fail(p, "version '%s' is not supported; this program reads version 1",
                            field[0] + 8);
            p->version = 1;
            return 1;
        }
        if (count == 1 && !strncmp(field[0], "routing=", 8)) {
            for (int i = 0; i < MCF_ROUTINGS; i++)
                if (!strcmp(field[0] + 8, mcf_routing_names[i])) {
                    t->routing = (mcf_routing_mode)i;
                    return 1;
                }
            return fail(p, "'%s' is not a way to choose routes; write routing=hops, routing=latency, "
                        "routing=throughput or routing=manual", field[0] + 8);
        }
        if (count == 1 && !strcmp(field[0], "events=auto"))
            return t->events_at_start = 1;
        if (count == 1 && !strncmp(field[0], "reroute=", 8)) {
            double ms = -1;
            if (strcmp(field[0] + 8, "off") != 0 &&
                (!with_unit(field[0] + 8, (const char *const[]){"ms", "s", NULL}, (const double[]){1, 1000}, &ms) || ms > MCF_MOST_REROUTE_MS))
                return fail(p, "'%s' is not valid; write how long routers take to notice a failure, such as "
                            "reroute=5s, or reroute=off", field[0]);
            t->reroute_ms = (int)ms;
            return 1;
        }
        if (count == 1 && !strncmp(field[0], "mtu=", 4))
            return parse_mtu(field[0], &t->mtu) ||
                   fail(p, "'%s' is not a valid MTU; write a number from %d to %d", field[0] + 4,
                        MCF_LOWEST_MTU, MCF_HIGHEST_MTU);
        if (count == 1 && !strncmp(field[0], "currency=", 9)) {
            const size_t n = strlen(field[0] + 9);
            for (size_t i = 9; field[0][i]; i++)
                if (!isalpha((unsigned char)field[0][i]))
                    return fail(p, "write a currency like currency=USD");
            if (n < 1 || n >= sizeof t->currency)
                return fail(p, "write a currency like currency=USD");
            strcpy(t->currency, field[0] + 9);
            return 1;
        }
        return fail(p, "'%s' is not a global setting", field[0]);
    }
    if (!strcmp(section, "links"))
        return pass != 1 || parse_link(p, field, count);
    if (!strcmp(section, "layout"))
        return pass != 1 || parse_layout(p, field, count);
    if (!strcmp(section, "egress"))
        return pass != 2 || parse_egress(p, field, count);
    if (!strcmp(section, "events"))
        return pass != 2 || parse_event(p, field, count);

    for (int i = 0; i < KINDS; i++)
        if (!strcmp(section, kinds[i]))
            type = (int)types[i];
    if (field[0][0] != '-') {
        if (pass != 0) {
            *device = find_device(t, field[0]);
            return 1;
        }
        if (count > 2)
            return fail(p, "write a device as name|Description");
        *device = add_device(p, (mcf_device_type)type, field[0], count > 1 ? field[1] : field[0]);
        return *device >= 0;
    }
    if (*device < 0)
        return fail(p, "'%s' must follow the device it belongs to", field[0]);
    if (type == MCF_BACKBONE) {
        if (!strcmp(field[0], "-region"))
            return pass != 0 || parse_region(p, *device, field, count);
        if (!strcmp(field[0], "-metrics"))
            return pass != 1 || parse_metrics(p, *device, field, count);
        if (!strcmp(field[0], "-path"))
            return pass != 2 || parse_path(p, *device, field, count, 1);
        if (!strcmp(field[0], "-oneway"))
            return pass != 2 || parse_path(p, *device, field, count, 0);
        if (!strcmp(field[0], "-egress"))
            return pass != 1 || parse_prices(p, *device, field, count);
    } else if (!strcmp(field[0], "-iface"))
        return pass != 0 || parse_iface(p, *device, field, count);
    if (!strcmp(field[0], "-reserve") && (type == MCF_ROUTER || type == MCF_BACKBONE))
        return pass != 2 || parse_reservation(p, *device, field, count);
    if (!strcmp(field[0], "-route") && type == MCF_ROUTER)
        return pass != 2 || parse_route(p, *device, field, count);
    if ((!strcmp(field[0], "-rule") || !strcmp(field[0], "-otherwise")) && type == MCF_ROUTER)
        return pass != 2 || parse_rule(p, *device, field, count);
    if (type == MCF_TEST && !strcmp(field[0], "-send"))
        return pass != 0 || parse_stream(p, *device, field, count);
    if (type == MCF_TEST && !strcmp(field[0], "-forward")) /* once all devices and listeners are known */
        return pass != 1 || parse_forward(p, *device, field, count);
    if (type == MCF_TEST && !strcmp(field[0], "-listen"))
        return pass != 0 || parse_listener(p, *device, field, count);
    return fail(p, "'%s' is not a setting for this kind of device", field[0]);
}

static int lan_root(int *joined, int i)
{
    while (joined[i] != i)
        i = joined[i] = joined[joined[i]];
    return i;
}

/* Finds out what shares a network. Each interface is one place, and each VLAN of a switch. */
static int find_lans(parser *p)
{
    enum { PLACES = MCF_MAX_IFACES + MCF_MAX_DEVICES * MCF_MAX_VLANS };
    mcf_topology *t = p->t;
    int *joined = malloc(PLACES * sizeof *joined), *lan = malloc(PLACES * sizeof *lan), ok = joined && lan;
    for (int i = 0; ok && i < PLACES; i++) {
        joined[i] = i;
        lan[i] = -1;
    }
    /* A switch keeps VLANs apart if anything around it has to do with them. */
    for (int i = 0; i < t->link_count; i++) {
        const mcf_link *l = &t->links[i];
        const int a = t->ifaces[l->a].device, b = t->ifaces[l->b].device;
        int tagged = l->vlan || l->trunk;
        for (int k = 0; k < t->iface_count; k++)
            tagged |= t->ifaces[k].vlan && (t->ifaces[k].parent == l->a || t->ifaces[k].parent == l->b);
        t->has_vlans[a] |= tagged && t->devices[a].type == MCF_SWITCH;
        t->has_vlans[b] |= tagged && t->devices[b].type == MCF_SWITCH;
    }
    for (int i = 0; i < t->iface_count; i++) {
        mcf_iface *x = &t->ifaces[i];
        const int link = x->vlan ? t->ifaces[x->parent].link : -1;
        if (link >= 0 && t->links[link].trunk && mcf_link_carries(t, link, x->vlan))
            x->link = link;
    }
    for (int i = 0; ok && i < t->link_count; i++)
        for (int v = 0; ok && v < t->vlan_count; v++) {
            const int end[2] = {t->links[i].a, t->links[i].b};
            int at[2];
            if (!mcf_link_carries(t, i, t->vlans[v]))
                continue;
            for (int k = 0; k < 2; k++) {
                const int d = t->ifaces[end[k]].device;
                at[k] = mcf_is_switch(t, d) ? MCF_MAX_IFACES + d * MCF_MAX_VLANS + (t->has_vlans[d] ? v : 0) :
                        t->links[i].trunk ? mcf_vlan_iface(t, end[k], t->vlans[v]) : end[k];
            }
            if (at[0] < 0 || at[1] < 0)
                continue;
            const int a = lan_root(joined, at[0]), b = lan_root(joined, at[1]);
            if (a == b)
                ok = fail_at(p, p->link_line[i], "the link between '%s' and '%s' makes a loop, which would flood the network",
                             t->devices[t->ifaces[end[0]].device].name, t->devices[t->ifaces[end[1]].device].name);
            joined[b] = a;
        }
    /* A LAN is known by the first interface there. A trunk counts as VLAN 1. */
    for (int i = 0; ok && i < t->iface_count; i++) {
        mcf_iface *x = &t->ifaces[i];
        const mcf_link *l = x->link < 0 ? NULL : &t->links[x->link];
        int at = i;
        if (mcf_is_switch(t, x->device) && (!l || !l->trunk || mcf_link_carries(t, x->link, 1)))
            at = MCF_MAX_IFACES + x->device * MCF_MAX_VLANS + (l && l->vlan ? find_vlan(t, l->vlan) : 0);
        at = lan_root(joined, at);
        if (lan[at] < 0)
            lan[at] = i;
        x->lan = lan[at];
    }
    for (int d = 0; ok && d < t->device_count; d++)
        for (int v = 0; v < MCF_MAX_VLANS; v++)
            t->lans[d][v] = (int16_t)lan[lan_root(joined, MCF_MAX_IFACES + d * MCF_MAX_VLANS + v)];
    free(joined);
    free(lan);
    return ok;
}

/* Checks an address against another device's address on the same network. */
static int check_neighbor(parser *p, int i, int k)
{
    mcf_topology *t = p->t;
    const mcf_iface *f = &t->ifaces[i], *g = &t->ifaces[k];
    const char *a = t->devices[g->device].name, *b = t->devices[f->device].name;
    if (f->mask != g->mask || (f->address ^ g->address) & f->mask)
        return fail_at(p, p->iface_line[i], "'%s' and '%s' are on the same network, so their addresses must "
                                            "be in the same subnet", a, b);
    if (f->address == g->address)
        return fail_at(p, p->iface_line[i], "'%s' and '%s' have the same address", a, b);
    if (f->dhcp && g->dhcp)
        return fail_at(p, p->iface_line[i], "'%s' and '%s' both run DHCP on the same network", a, b);
    if ((g->dhcp && f->address >= g->first && f->address <= g->last) ||
        (f->dhcp && g->address >= f->first && g->address <= f->last))
        return fail_at(p, p->iface_line[i], "'%s' and '%s' are on the same network, and the address of one is "
                                            "in the DHCP range of the other", a, b);
    return 1;
}

/* Test hosts use the router on their network, unless they name a gateway. */
static int check_test(parser *p, int i)
{
    mcf_topology *t = p->t;
    mcf_iface *f = &t->ifaces[i];
    for (int k = 0; k < t->iface_count; k++) {
        const mcf_iface *g = &t->ifaces[k];
        if (k == i || !g->address)
            continue;
        if (!memcmp(f->mac, g->mac, 6))
            return fail_at(p, p->iface_line[i], "'%s' and '%s' have the same MAC address; rename one",
                           t->devices[g->device].name, t->devices[f->device].name);
        if (g->lan != f->lan)
            continue;
        if (!check_neighbor(p, i, k))
            return 0;
        if (!f->gateway && mcf_is_router(t, g->device))
            f->gateway = g->address;
        if (f->bits6 && g->bits6 && mcf_ip6_is_none(&f->gateway6) && mcf_is_router(t, g->device))
            f->gateway6 = g->address6;
    }
    return 1;
}

/* An address may belong to a VM, so only names are checked. */
static int check_stream(parser *p, int i)
{
    const char *wrong = mcf_flow_problem(p->t, &p->t->streams[i]);
    return !wrong || fail_at(p, p->stream_line[i], "'%s' cannot be sent to: %s", p->t->streams[i].to, wrong);
}

/* Why packets from a device cannot go to this, or NULL. */
static const char *target_problem(const mcf_topology *t, int device, const char *to)
{
    uint32_t ip;
    mcf_ip6 six;
    int k = mcf_topology_find(t, to), d = find_device(t, to);
    if (parse_ip(to, &ip) && ip)
        return NULL;
    if (mcf_ip6_read(to, &six))
        return mcf_ip6_is_none(&six) || mcf_ip6_is_ip(&six, NULL) || mcf_ip6_is_local(&six) || six.b[0] == 0xFF ? "that is not the address of a device in this network" : NULL;
    if (k < 0)
        k = mcf_topology_region(t, to);
    if (d < 0 && k < 0)
        return "there is no such device";
    if (d < 0)
        d = t->ifaces[k].device;
    if (mcf_is_switch(t, d) && mcf_topology_region(t, to) < 0)
        return "a switch has no address";
    return d == device ? "that is the device itself" : NULL;
}

const char *mcf_forward_problem(const mcf_topology *t, const mcf_forward *w) { return target_problem(t, w->device, w->to); }
const char *mcf_flow_problem(const mcf_topology *t, const mcf_flow *s) { return target_problem(t, s->device, s->to); }

int mcf_read_subnet(const char *s, uint32_t *network, uint32_t *mask)
{
    char ip[16];
    const char *slash = strchr(s, '/');
    const size_t n = slash ? (size_t)(slash - s) : strlen(s);
    unsigned bits = 32;
    char rest;
    if (n >= sizeof ip || (slash && (!isdigit((unsigned char)slash[1]) || sscanf(slash + 1, "%2u%c", &bits, &rest) != 1 || bits > 32)))
        return 0;
    memcpy(ip, s, n);
    ip[n] = '\0';
    if (!parse_ip(ip, network))
        return 0;
    *mask = bits ? 0xFFFFFFFFu << (32 - bits) : 0;
    *network &= *mask;
    return 1;
}

int mcf_read_subnet6(const char *s, mcf_ip6 *network, int *bits)
{
    *bits = 128;
    if (!(strchr(s, '/') ? mcf_ip6_read_prefix(s, network, bits) : mcf_ip6_read(s, network)))
        return 0;
    *network = mcf_ip6_network(network, *bits);
    return 1;
}

/* --- Manual routes ---------------------------------------------------------- */

int mcf_topology_toward(const mcf_topology *t, int device, uint32_t ip)
{
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->device == device && x->address && !((x->address ^ ip) & x->mask))
            return i;
    }
    return -1;
}

int mcf_topology_toward6(const mcf_topology *t, int device, const mcf_ip6 *ip)
{
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->device == device && x->bits6 && mcf_ip6_near(&x->address6, ip, x->bits6))
            return i;
    }
    return -1;
}

int mcf_route_read_network(const char *s, mcf_manual_route *r)
{
    r->network = r->mask = 0;
    r->six = strchr(s, ':') != NULL;
    r->bits6 = 0;
    memset(&r->network6, 0, sizeof r->network6);
    if (!r->six)
        return !strcmp(s, "default") || (mcf_read_subnet(s, &r->network, &r->mask) && r->network >> 28 < 14);
    if (!mcf_read_subnet6(s, &r->network6, &r->bits6) || (!r->bits6 && strcmp(s, "::/0") != 0))
        return 0;
    return !r->bits6 || (r->network6.b[0] != 0xFF && !mcf_ip6_is_local(&r->network6));
}

void mcf_route_format(char to[MCF_IP6_TEXT + 4], char via[MCF_IP6_TEXT], const mcf_manual_route *r)
{
    if (r->six) {
        mcf_ip6_format(to, &r->network6);
        snprintf(to + strlen(to), 5, "/%d", r->bits6);
        mcf_ip6_format(via, &r->via6);
    } else {
        mcf_format_subnet(to, r->network, r->mask);
        mcf_format_ip(via, r->via);
    }
}

int mcf_route_same(const mcf_manual_route *a, const mcf_manual_route *b)
{
    return a->device == b->device && a->six == b->six &&
           (a->six ? a->bits6 == b->bits6 && mcf_ip6_same(&a->network6, &b->network6) : a->network == b->network && a->mask == b->mask);
}

static const char *read_route6(const mcf_topology *t, mcf_manual_route *r, const char *via)
{
    if (!mcf_ip6_read(via, &r->via6))
        return r->bits6 ? "the next router must have an IPv6 address too, such as fd00:12::2" : "the next router must be an address, such as fd00:12::2";
    const int i = mcf_topology_toward6(t, r->device, &r->via6);
    if (i < 0)
        return "the next router must be on one of this router's own IPv6 networks, by its address there";
    const mcf_iface *x = &t->ifaces[i];
    const mcf_ip6 net = mcf_ip6_network(&x->address6, x->bits6);
    if (mcf_ip6_same(&r->via6, &x->address6))
        return "the next router cannot be this router itself";
    if (mcf_ip6_same(&r->via6, &net))
        return "the next router's address belongs to the network itself, not to a router";
    for (int k = 0; k < t->iface_count; k++)
        if (t->ifaces[k].device == r->device && t->ifaces[k].bits6 && t->ifaces[k].bits6 == r->bits6 &&
            mcf_ip6_near(&t->ifaces[k].address6, &r->network6, r->bits6))
            return "this router is on that network itself, so it needs no route to it";
    return NULL;
}

const char *mcf_route_read(const mcf_topology *t, mcf_manual_route *r, int router, char **field, int count)
{
    memset(r, 0, sizeof *r);
    if (count != 2)
        return "write a route like -route|10.0.2.0/24|10.0.12.2, with the network and the address of the next router; "
               "or with 'default' for all other networks";
    r->device = router;
    if (!mcf_route_read_network(field[0], r))
        return "a route leads to a network such as 10.0.2.0/24 or fd00:2::/64, or to 'default'";
    if (!strcmp(field[0], "default") && strchr(field[1], ':'))
        r->six = 1;
    if (r->six)
        return read_route6(t, r, field[1]);
    if (!parse_ip(field[1], &r->via))
        return "the next router must be an address, such as 10.0.12.2";
    const int i = mcf_topology_toward(t, router, r->via);
    if (i < 0)
        return "the next router must be on one of this router's own networks";
    const mcf_iface *x = &t->ifaces[i];
    if (r->via == x->address)
        return "the next router cannot be this router itself";
    if (r->via == (x->address & x->mask) || r->via == (x->address | ~x->mask))
        return "the next router's address belongs to the network itself, not to a router";
    for (int k = 0; k < t->iface_count; k++)
        if (t->ifaces[k].device == router && t->ifaces[k].address && t->ifaces[k].mask == r->mask &&
            (t->ifaces[k].address & r->mask) == r->network)
            return "this router is on that network itself, so it needs no route to it";
    return NULL;
}

static int parse_route(parser *p, int router, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->routes.count == MCF_MAX_ROUTES)
        return fail(p, "there are more than %d routes", MCF_MAX_ROUTES);
    mcf_manual_route *r = &t->routes.list[t->routes.count];
    const char *wrong = mcf_route_read(t, r, router, field + 1, count - 1);
    if (wrong)
        return fail(p, "%s", wrong);
    for (int i = 0; i < t->routes.count; i++)
        if (mcf_route_same(&t->routes.list[i], r))
            return fail(p, "'%s' already has a route to '%s'", t->devices[router].name, field[1]);
    t->routes.count++;
    return 1;
}

/* --- Firewalls -------------------------------------------------------------- */

int mcf_read_verdict(const char *s, mcf_verdict *out)
{
    for (int i = 0; i < MCF_VERDICTS; i++)
        if (!strcmp(s, mcf_verdict_names[i])) {
            *out = (mcf_verdict)i;
            return 1;
        }
    return 0;
}

static const char *read_side(const mcf_topology *t, char *out, size_t size, const char *s)
{
    uint32_t network, mask;
    mcf_ip6 network6;
    int bits;
    if (strlen(s) >= size)
        return "there is no such device";
    strcpy(out, s);
    return !strcmp(s, "any") || !strcmp(s, "internet") || mcf_read_subnet(s, &network, &mask) || mcf_read_subnet6(s, &network6, &bits) ? NULL : target_problem(t, -1, s);
}

/* Reads "any", "icmp", "tcp", "udp/53" or "tcp/5000-5010". */
static int read_service(const char *s, mcf_rule *r)
{
    char rest;
    r->protocol = !strncmp(s, "tcp", 3) ? 6 : !strncmp(s, "udp", 3) ? 17 : !strcmp(s, "icmp") ? 1 : 0;
    r->first = r->last = 0;
    if (!strcmp(s, "any") || r->protocol == 1 || (r->protocol && !s[3]))
        return 1;
    if (!r->protocol || s[3] != '/' || !isdigit((unsigned char)s[4]))
        return 0;
    const int n = sscanf(s + 4, "%5u-%5u%c", &r->first, &r->last, &rest);
    if (n == 1 && !strchr(s, '-') && strspn(s + 4, "0123456789") == strlen(s + 4))
        r->last = r->first;
    else if (n != 2)
        return 0;
    return r->first >= 1 && r->last >= r->first && r->last <= 65535;
}

void mcf_rule_service(char out[24], const mcf_rule *r)
{
    const char *name = r->protocol == 6 ? "tcp" : r->protocol == 17 ? "udp" : r->protocol == 1 ? "icmp" : "any";
    if (!r->first)
        snprintf(out, 24, "%s", name);
    else if (r->first == r->last)
        snprintf(out, 24, "%s/%u", name, r->first);
    else
        snprintf(out, 24, "%s/%u-%u", name, r->first, r->last);
}

const char *mcf_rule_read(const mcf_topology *t, mcf_rule *r, int router, char **field, int count)
{
    if (count != 4 || !mcf_read_verdict(field[0], &r->verdict))
        return "write a rule like -rule|allow|any|server|tcp/80, with allow, block or reject, where packets come from, "
               "where they go, and what they are";
    r->router = router;
    const char *wrong = read_side(t, r->from, sizeof r->from, field[1]);
    if (!wrong)
        wrong = read_side(t, r->to, sizeof r->to, field[2]);
    uint32_t network, mask;
    mcf_ip6 network6;
    int bits;
    const int six = mcf_read_subnet6(r->from, &network6, &bits), six_too = mcf_read_subnet6(r->to, &network6, &bits);
    if (!wrong && ((six && mcf_read_subnet(r->to, &network, &mask)) || (six_too && mcf_read_subnet(r->from, &network, &mask))))
        wrong = "no packet goes from IPv4 to IPv6, or back, so write both addresses of one kind";
    if (!wrong && !read_service(field[3], r))
        wrong = "a rule is for 'any', 'icmp', 'tcp', 'udp', a port such as tcp/80, or ports such as udp/5000-5010";
    return wrong;
}

static int parse_rule(parser *p, int router, char **field, int count)
{
    mcf_topology *t = p->t;
    if (!strcmp(field[0], "-otherwise"))
        return (count == 2 && mcf_read_verdict(field[1], &t->rules.otherwise[router])) ||
               fail(p, "write what happens to packets that fit no rule like -otherwise|block, or with allow or reject");
    if (t->rules.count == MCF_MAX_RULES)
        return fail(p, "there are more than %d firewall rules", MCF_MAX_RULES);
    const char *wrong = mcf_rule_read(t, &t->rules.list[t->rules.count], router, field + 1, count - 1);
    if (wrong)
        return fail(p, "%s", wrong);
    t->rules.count++;
    return 1;
}

const char *mcf_egress_read(const mcf_topology *t, mcf_egress *e, char **field, int count)
{
    uint32_t network, mask;
    mcf_ip6 network6;
    int bits;
    if (count != 3 || strlen(field[1]) >= sizeof e->to)
        return "write an egress cost like client.int1|server|0.09, for each GB; or with 'default' for all other destinations";
    e->iface = mcf_topology_find(t, field[0]);
    if (e->iface < 0 || t->ifaces[e->iface].wildcard)
        return "there is no such interface to send from";
    const mcf_device_type type = t->devices[t->ifaces[e->iface].device].type;
    if (type != MCF_HOST && type != MCF_TEST && type != MCF_ROUTER)
        return "only hosts, test hosts and routers can have egress costs; use the other end of the link";
    strcpy(e->to, field[1]);
    if (strcmp(e->to, "default") != 0 && !mcf_read_subnet(e->to, &network, &mask) && !mcf_read_subnet6(e->to, &network6, &bits)) {
        const char *wrong = target_problem(t, t->ifaces[e->iface].device, e->to);
        if (wrong)
            return wrong;
    }
    if (!mcf_price_read(field[2], &e->price))
        return "the price for each GB must be a number such as 0.09";
    return NULL;
}

int mcf_price_read(const char *s, double *price)
{
    char *end = NULL;
    *price = isdigit((unsigned char)s[0]) ? strtod(s, &end) : -1;
    return *price >= 0 && !*end && *price <= 1e6;
}

static int parse_egress(parser *p, char **field, int count)
{
    mcf_topology *t = p->t;
    if (mcf_topology_region(t, field[0]) >= 0) { /* one price of a cloud, instead of that in its file */
        mcf_region_path *path = count == 3 ? mcf_region_price(t, field[0], field[1]) : NULL;
        double price;
        if (!path)
            return fail(p, "write a price of a region like aws.us-east-1|gcp.us-east1|0.09, or with 'internet'");
        if (!mcf_price_read(field[2], &price))
            return fail(p, "the price for each GB must be a number such as 0.09");
        set_price(path, price, 1e9);
        return 1;
    }
    if (t->egress_count == MCF_MAX_EGRESS)
        return fail(p, "there are more than %d egress costs", MCF_MAX_EGRESS);
    mcf_egress *e = &t->egress[t->egress_count];
    const char *wrong = mcf_egress_read(t, e, field, count);
    if (wrong)
        return fail(p, "%s", wrong);
    for (int i = 0; i < t->egress_count; i++) {
        if (t->egress[i].iface != e->iface)
            continue;
        if (!strcmp(t->egress[i].to, e->to))
            return fail(p, "'%s' already has an egress cost for '%s'", field[0], e->to);
        if (!strcmp(t->egress[i].to, "default"))
            return fail(p, "the default must be the last egress cost of '%s', because the first that fits counts", field[0]);
    }
    t->egress_count++;
    return 1;
}

/* --- Events ---------------------------------------------------------------- */

/* Whether words such as "delay=50ms" or "down" can change a link. */
static const char *change_problem(char **word, int count)
{
    mcf_link_settings s = {0};
    int delays = 0;
    for (int i = 0; i < count; i++) {
        delays += !strncmp(word[i], "delay=", 6) || !strncmp(word[i], "rtt=", 4);
        if (strcmp(word[i], "up") != 0 && strcmp(word[i], "down") != 0 && strcmp(word[i], "reset") != 0 && !mcf_settings_apply(&s, word[i]))
            return "a link or path is changed with down, up, reset, or settings such as delay=50ms or loss=1%";
    }
    return count < 1 ? "write what changes, such as down, up or delay=50ms" : delays > 1 ? "use only one of 'delay' and 'rtt'" : NULL;
}

static const char *event_problem(const mcf_topology *t, char **word, int count)
{
    if (count >= 2 && !strcmp(word[0], "link")) {
        const int i = mcf_topology_find(t, word[1]);
        return i < 0 || t->ifaces[i].link < 0 ? "there is no link at that interface" : change_problem(word + 2, count - 2);
    }
    if (count >= 3 && (!strcmp(word[0], "path") || !strcmp(word[0], "oneway"))) {
        const int a = mcf_topology_region(t, word[1]), b = mcf_topology_region(t, word[2]);
        return a < 0 || b < 0 || a == b || t->ifaces[a].device != t->ifaces[b].device ?
               "those are not two regions of one cloud" : change_problem(word + 3, count - 3);
    }
    if (count == 3 && !strcmp(word[0], "power")) {
        const int d = find_device(t, word[1]);
        return d < 0 ? "there is no device of that name" :
               t->devices[d].type == MCF_HOST ? "a host is its virtual machine, which has its own power; take its link down instead" :
               strcmp(word[2], "on") != 0 && strcmp(word[2], "off") != 0 ? "a device can only be turned 'on' or 'off'" : NULL;
    }
    if (count >= 2 && count <= 4 && !strcmp(word[0], "traffic") && (!strcmp(word[1], "start") || !strcmp(word[1], "stop"))) {
        const int d = count > 2 ? find_device(t, word[2]) : -1;
        return count > 2 && (d < 0 || t->devices[d].type != MCF_TEST) ? "there is no test host of that name" : NULL;
    }
    return "write an event like 10s|link|r1.int2|down, 20s|power|r2|off, 30s|path|aws.us-east-1|gcp.us-east1|delay=80ms "
           "or 40s|traffic|start|client|web";
}

const char *mcf_event_read(const mcf_topology *t, mcf_event *e, char **field, int count)
{
    double ms;
    size_t n = 0;
    if (count < 2 || !with_unit(field[0], (const char *const[]){"ms", "s", "min", NULL}, (const double[]){1, 1000, 60000}, &ms) || ms > 86400000)
        return "an event begins with a time after the start, such as 10s, 500ms or 2min, and at most 1440min";
    e->at_ms = (int64_t)(ms + 0.5);
    const char *wrong = event_problem(t, field + 1, count - 1);
    for (int i = 1; !wrong && i < count; i++) {
        n += (size_t)snprintf(e->what + n, sizeof e->what - n, "%s%s", i > 1 ? "|" : "", field[i]);
        if (n >= sizeof e->what)
            wrong = "the event is too long";
    }
    return wrong;
}

void mcf_event_time(char out[24], int64_t at_ms) { snprintf(out, 24, "%.12gs", (double)at_ms / 1000); }

static int parse_event(parser *p, char **field, int count)
{
    mcf_topology *t = p->t;
    if (t->event_count == MCF_MAX_EVENTS)
        return fail(p, "there are more than %d events", MCF_MAX_EVENTS);
    const char *wrong = mcf_event_read(t, &t->events[t->event_count], field, count);
    if (wrong)
        return fail(p, "%s", wrong);
    if (!strcmp(field[1], "traffic") && count == 5) { /* in a running network, others can be added */
        const int d = find_device(t, field[3]);
        int found = 0;
        unsigned port = 0;
        const int tcp = !strncmp(field[4], "tcp/", 4), named = tcp || !strncmp(field[4], "udp/", 4);
        if (named)
            read_port(field[4] + 4, &port);
        for (int i = 0; i < t->stream_count; i++)
            found |= t->streams[i].device == d && !strcmp(t->streams[i].name, field[4]);
        for (int i = 0; named && i < t->listener_count; i++)
            found |= t->listeners[i].device == d && t->listeners[i].tcp == tcp && t->listeners[i].port == port;
        for (int i = 0; named && i < t->forward_count; i++)
            found |= t->forwards[i].device == d && t->forwards[i].tcp == tcp && t->forwards[i].port == port;
        if (!found)
            return fail(p, "'%s' has no stream, listener or forwarded port named '%s'", field[3], field[4]);
    }
    t->event_count++;
    return 1;
}

static int check_ip6(parser *p, int i)
{
    mcf_topology *t = p->t;
    const mcf_iface *f = &t->ifaces[i];
    for (int k = 0; k < i; k++) {
        const mcf_iface *g = &t->ifaces[k];
        const char *a = t->devices[g->device].name, *b = t->devices[f->device].name;
        if (!g->bits6)
            continue;
        if (f->lan == g->lan && f->device != g->device) {
            if (f->bits6 != g->bits6 || !mcf_ip6_near(&f->address6, &g->address6, f->bits6))
                return fail_at(p, p->iface_line[i], "'%s' and '%s' are on the same network, so their IPv6 addresses must "
                                                    "have the same prefix", a, b);
            if (mcf_ip6_same(&f->address6, &g->address6))
                return fail_at(p, p->iface_line[i], "'%s' and '%s' have the same IPv6 address", a, b);
        } else if (mcf_ip6_near(&f->address6, &g->address6, f->bits6 < g->bits6 ? f->bits6 : g->bits6)) {
            return fail_at(p, p->iface_line[i], "this IPv6 prefix overlaps another one on '%s'; every network needs its own", a, "");
        }
        if (f->device == g->device && t->devices[f->device].type == MCF_BACKBONE) {
            const unsigned there = t->paths[f->region][g->region].settings.mtu, back = t->paths[g->region][f->region].settings.mtu;
            if ((there && there < MCF_IP6_MTU) || (back && back < MCF_IP6_MTU))
                return fail_at(p, p->iface_line[i], "IPv6 needs an MTU of at least 1280, also from here to '%s'",
                               t->devices[t->ifaces[mcf_topology_peer(t, k)].device].name, "");
        }
    }
    for (int k = 0; k < t->link_count; k++) {
        const unsigned mtu = t->links[k].settings.mtu ? t->links[k].settings.mtu : t->mtu ? t->mtu : MCF_MTU;
        if (mtu < MCF_IP6_MTU && mcf_link_in_lan(t, k, f->lan))
            return fail_at(p, p->link_line[k], "IPv6 needs an MTU of at least 1280, and '%s' has an IPv6 address on this network",
                           t->devices[f->device].name, "");
    }
    return 1;
}

/* Works out which interfaces share a network, and checks the whole design. */
static int check(parser *p)
{
    mcf_topology *t = p->t;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *f = &t->ifaces[i];
        int vlans = 0;
        for (int k = 0; k < t->iface_count; k++)
            vlans |= t->ifaces[k].vlan && t->ifaces[k].parent == i;
        if (t->devices[f->device].type == MCF_ROUTER && !f->address && !f->nat && !vlans)
            return fail_at(p, p->iface_line[i], "a router interface needs either 'address=' or 'nat'", "", "");
    }
    if (!find_lans(p))
        return 0;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *f = &t->ifaces[i];
        if (!mcf_is_router(t, f->device) || !f->address)
            continue;
        for (int k = 0; k < i; k++) {
            const mcf_iface *g = &t->ifaces[k];
            const char *a = t->devices[g->device].name, *b = t->devices[f->device].name;
            if (!mcf_is_router(t, g->device) || !g->address)
                continue;
            if (f->lan == g->lan && f->device != g->device && t->devices[f->device].type == MCF_ROUTER &&
                t->devices[g->device].type == MCF_ROUTER) {
                if (!check_neighbor(p, i, k))
                    return 0;
            } else if (!((f->address ^ g->address) & f->mask & g->mask) &&
                     (f->device == g->device || (f->link >= 0 && g->link >= 0)))
                return fail_at(p, p->iface_line[i], "this subnet overlaps another one on "
                                                    "'%s'; every network needs its own", a, "");
            else if (f->lan == g->lan)
                return fail_at(p, p->iface_line[i], "routers '%s' and '%s' share a network, "
                                                    "which is not supported yet", a, b);
            if (!memcmp(f->mac, g->mac, 6))
                return fail_at(p, p->iface_line[i], "'%s' and '%s' have the same MAC address; "
                                                    "set another with 'mac='", a, b);
        }
    }
    for (int i = 0; i < t->iface_count; i++)
        if (t->devices[t->ifaces[i].device].type == MCF_TEST && !check_test(p, i))
            return 0;
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].bits6 && !check_ip6(p, i))
            return 0;
    for (int i = 0; i < t->stream_count; i++)
        if (!check_stream(p, i))
            return 0;
    for (int i = 0; i < t->device_count; i++) {
        int nats = 0;
        for (int k = 0; k < t->iface_count; k++)
            nats += t->ifaces[k].device == i && t->ifaces[k].nat;
        if (nats > 1 && t->devices[i].type == MCF_ROUTER)
            return fail_at(p, p->device_line[i], "'%s' has more than one 'nat' interface",
                           t->devices[i].name, "");
    }
    p->line = 0;
    for (int i = 0; i < t->reservation_count; i++) {
        const mcf_reservation *r = &t->reservations[i];
        char ip[16];
        mcf_format_ip(ip, r->address);
        if (t->ifaces[r->host_iface].lan != t->ifaces[r->router_iface].lan)
            return fail(p, "%s is reserved for '%s', but that host is on another network", ip,
                        t->devices[t->ifaces[r->host_iface].device].name);
        for (int k = 0; k < t->iface_count; k++)
            if (t->ifaces[k].address == r->address && t->ifaces[k].lan == t->ifaces[r->host_iface].lan)
                return fail(p, "%s is reserved for a host, but '%s' uses it", ip,
                            t->devices[t->ifaces[k].device].name);
    }
    return check_metrics(p);
}

static int parse_in(mcf_topology *t, const char *text, const char *folder)
{
    memset(t, 0, sizeof *t);
    strcpy(t->currency, "USD");
    t->reroute_ms = MCF_REROUTE_MS;
    t->vlans[t->vlan_count++] = 1;
    parser *p = calloc(1, sizeof *p);
    if (!p)
        return 0;
    p->t = t;
    p->folder = folder;
    int ok = 1;
    for (int pass = 0; ok && pass < 3; pass++) {
        char section[24] = "", line[1024];
        int device = -1;
        const char *s = text;
        if (!strncmp(s, "\xEF\xBB\xBF", 3))
            s += 3; /* some Windows editors mark UTF-8 files like this */
        for (p->line = 1; ok && *s; p->line++) {
            size_t n = strcspn(s, "\n");
            if (n >= sizeof line) {
                ok = fail(p, "the line is too long");
                break;
            }
            memcpy(line, s, n);
            line[n] = '\0';
            ok = parse_line(p, pass, section, &device, line);
            s += n + (s[n] == '\n');
        }
    }
    if (ok) {
        p->line = 0;
        ok = p->version ? check(p) : fail(p, "'version=1' is missing from [global]");
    }
    if (!t->mtu)
        t->mtu = MCF_MTU;
    for (int i = 0; i < t->link_count; i++)
        if (!t->links[i].settings.mtu)
            t->links[i].settings.mtu = t->mtu;
    for (int a = 0; a < t->region_count; a++)
        for (int b = 0; b < t->region_count; b++)
            if (!t->paths[a][b].settings.mtu)
                t->paths[a][b].settings.mtu = t->mtu;
    free(p);
    return ok;
}

int mcf_topology_parse(mcf_topology *t, const char *text) { return parse_in(t, text, ""); }

int mcf_topology_load(mcf_topology *t, const char *path)
{
    enum { LIMIT = 1 << 20 };
    memset(t, 0, sizeof *t);
    FILE *f = fopen(path, "rb");
    char *text = malloc(LIMIT + 1);
    size_t n = f && text ? fread(text, 1, LIMIT, f) : 0;
    int ok = f && text && !ferror(f) && n < LIMIT && !memchr(text, 0, n);
    if (ok) {
        text[n] = '\0';
        char folder[1024] = "";
        size_t end = strlen(path);
        while (end && path[end - 1] != '/' && path[end - 1] != '\\')
            end--;
        if (end < sizeof folder)
            memcpy(folder, path, end);
        ok = parse_in(t, text, folder);
    } else {
        snprintf(t->error, sizeof t->error, f ? "this is not a topology file"
                                              : "the file cannot be opened");
    }
    if (f)
        fclose(f);
    free(text);
    return ok;
}
