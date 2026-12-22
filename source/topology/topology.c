/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "topology/topology.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/sha256.h"

enum { MAX_FIELDS = 16 };

typedef struct {
    mcf_topology *t;
    int line, version;
    int device_line[MCF_MAX_DEVICES], iface_line[MCF_MAX_IFACES], link_line[MCF_MAX_LINKS];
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
    return d < 0 ? -1 : find_iface(t, d, dot + 1);
}

int mcf_topology_peer(const mcf_topology *t, int iface)
{
    int link = t->ifaces[iface].link;
    if (link < 0)
        return -1;
    return t->links[link].a == iface ? t->links[link].b : t->links[link].a;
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

static int parse_iface(parser *p, int device, char **field, int count)
{
    mcf_topology *t = p->t;
    int router = t->devices[device].type == MCF_ROUTER, has_mac = 0;
    size_t n;
    if (count < 2 || !valid_name(field[1], MCF_IFACE_NAME, 0))
        return fail(p, "an interface needs a name of up to %d letters and digits",
                    MCF_IFACE_NAME - 1);
    if (find_iface(t, device, field[1]) >= 0)
        return fail(p, "'%s' already has an interface named '%s'", t->devices[device].name, field[1]);
    int i = add_iface(p, device, field[1]);
    if (i < 0)
        return 0;
    mcf_iface *f = &t->ifaces[i];
    n = strlen(f->name);
    if (t->devices[device].type == MCF_SWITCH && n > 1 && f->name[n - 1] == 'X')
        f->wildcard = 1;
    for (int k = 2; k < count; k++) {
        char *value = strchr(field[k], '=');
        if (!router)
            return fail(p, "'%s' is not a setting for this kind of device", field[k]);
        if (!strcmp(field[k], "nat")) {
            f->nat = 1;
            continue;
        }
        if (value)
            *value++ = '\0';
        if (value && !strcmp(field[k], "address")) {
            if (!parse_address(p, f, value))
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
    if (!router)
        return 1;
    if (!f->nat == !f->address)
        return fail(p, "a router interface needs either 'address=' or 'nat'");
    if (f->nat && (f->dhcp || f->first))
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
        char name[MCF_DEVICE_NAME + MCF_IFACE_NAME + 1];
        uint8_t hash[32];
        snprintf(name, sizeof name, "%s.%s", t->devices[device].name, f->name);
        mcf_sha256(name, strlen(name), hash);
        memcpy(f->mac, "\x02\x4D\x43", 3);
        memcpy(f->mac + 3, hash, 3);
    }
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

static int parse_link(parser *p, char **field, int count)
{
    static const char *const times[] = {"us", "ms", "s", NULL};
    static const double time_scale[] = {1, 1000, 1000000};
    static const char *const rates[] = {"kbps", "mbps", "gbps", NULL};
    static const double rate_scale[] = {1e3, 1e6, 1e9};
    static const char *const percent[] = {"%", NULL};
    static const double percent_scale[] = {0.01};
    mcf_topology *t = p->t;
    int has_delay = 0;
    if (count < 2)
        return fail(p, "a link joins two interfaces, like client.int1|s1.int1");
    if (t->link_count == MCF_MAX_LINKS)
        return fail(p, "there are more than %d links", MCF_MAX_LINKS);
    mcf_link *link = &t->links[t->link_count];
    memset(link, 0, sizeof *link);
    if ((link->a = link_end(p, field[0])) < 0)
        return 0;
    t->ifaces[link->a].link = t->link_count;
    if ((link->b = link_end(p, field[1])) < 0)
        return 0;
    p->link_line[t->link_count] = p->line;
    t->ifaces[link->b].link = t->link_count++;
    for (int i = 2; i < count; i++) {
        char *value = strchr(field[i], '=');
        double n = 0;
        int ok = 0;
        if (value) {
            *value++ = '\0';
            if (!strcmp(field[i], "delay") || !strcmp(field[i], "rtt")) {
                if (has_delay++)
                    return fail(p, "use only one of 'delay' and 'rtt'");
                ok = with_unit(value, times, time_scale, &n);
                link->settings.delay_us = (uint64_t)(field[i][0] == 'r' ? n / 2 : n);
            } else if (!strcmp(field[i], "jitter")) {
                ok = with_unit(value, times, time_scale, &n);
                link->settings.jitter_us = (uint64_t)n;
            } else if (!strcmp(field[i], "loss")) {
                ok = with_unit(value, percent, percent_scale, &n) && n <= 1;
                link->settings.loss = n;
            } else if (!strcmp(field[i], "bandwidth")) {
                ok = with_unit(value, rates, rate_scale, &n) && n >= 1;
                link->settings.bandwidth_bps = (uint64_t)n;
            }
        }
        if (!ok)
            return fail(p, "'%s%s%s' is not a valid link setting", field[i],
                        value ? "=" : "", value ? value : "");
        link->settings.impaired |= n > 0;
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

/* --- Whole file ------------------------------------------------------------ */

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

/* Links and reservations can name devices that come later in the file, so
 * the first pass reads devices, the second links and the third reservations. */
static int parse_line(parser *p, int pass, char *section, int *device, char *line)
{
    static const char *const kinds[] = {"routers", "switches", "hosts"};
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
        if (!strcmp(section, "backbones"))
            return fail(p, "backbones are not supported yet");
        for (int i = 0; i < 3; i++)
            if (!strcmp(section, kinds[i]))
                return 1;
        if (strcmp(section, "global") != 0 && strcmp(section, "links") != 0)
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
        return fail(p, "'%s' is not a global setting", field[0]);
    }
    if (!strcmp(section, "links"))
        return pass != 1 || parse_link(p, field, count);

    for (int i = 0; i < 3; i++)
        if (!strcmp(section, kinds[i]))
            type = i;
    if (field[0][0] != '-') {
        if (pass != 0) {
            *device = find_device(t, field[0]);
            return 1;
        }
        if (count > 2 || !valid_name(field[0], MCF_DEVICE_NAME, 1))
            return fail(p, "'%s' is not a valid device; write name|Description, with a name of "
                           "up to %d letters, digits, dots and hyphens", field[0], MCF_DEVICE_NAME - 1);
        /* Names become file names, which ignore case on Windows. */
        for (int i = 0; i < t->device_count; i++) {
            const char *a = t->devices[i].name, *b = field[0];
            while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b))
                a++, b++;
            if (!*a && !*b)
                return fail(p, "there is already a device named '%s'", t->devices[i].name);
        }
        if (t->device_count == MCF_MAX_DEVICES)
            return fail(p, "there are more than %d devices", MCF_MAX_DEVICES);
        *device = t->device_count++;
        t->devices[*device].type = (mcf_device_type)type;
        strcpy(t->devices[*device].name, field[0]);
        snprintf(t->devices[*device].label, sizeof t->devices[*device].label, "%.80s",
                 count > 1 ? field[1] : field[0]);
        p->device_line[*device] = p->line;
        return 1;
    }
    if (*device < 0)
        return fail(p, "'%s' must follow the device it belongs to", field[0]);
    if (!strcmp(field[0], "-iface"))
        return pass != 0 || parse_iface(p, *device, field, count);
    if (!strcmp(field[0], "-reserve") && type == MCF_ROUTER)
        return pass != 2 || parse_reservation(p, *device, field, count);
    return fail(p, "'%s' is not a setting for this kind of device", field[0]);
}

static int lan_root(mcf_topology *t, int i)
{
    while (t->ifaces[i].lan != i)
        i = t->ifaces[i].lan;
    return i;
}

/* Works out which interfaces share a network, and checks the whole design. */
static int check(parser *p)
{
    mcf_topology *t = p->t;
    int first_port[MCF_MAX_DEVICES];
    for (int i = 0; i < t->device_count; i++)
        first_port[i] = -1;
    for (int i = 0; i < t->iface_count; i++) {
        int d = t->ifaces[i].device;
        t->ifaces[i].lan = i;
        if (t->devices[d].type != MCF_SWITCH)
            continue;
        if (first_port[d] < 0)
            first_port[d] = i;
        t->ifaces[i].lan = first_port[d];
    }
    for (int i = 0; i < t->link_count; i++) {
        int a = lan_root(t, t->links[i].a), b = lan_root(t, t->links[i].b);
        if (a == b)
            return fail_at(p, p->link_line[i],
                           "the link between '%s' and '%s' makes a loop, which would flood "
                           "the network",
                           t->devices[t->ifaces[t->links[i].a].device].name,
                           t->devices[t->ifaces[t->links[i].b].device].name);
        t->ifaces[b].lan = a;
    }
    for (int i = 0; i < t->iface_count; i++)
        t->ifaces[i].lan = lan_root(t, i);
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *f = &t->ifaces[i];
        if (t->devices[f->device].type != MCF_ROUTER || !f->address)
            continue;
        for (int k = 0; k < i; k++) {
            const mcf_iface *g = &t->ifaces[k];
            const char *a = t->devices[g->device].name, *b = t->devices[f->device].name;
            if (t->devices[g->device].type != MCF_ROUTER || !g->address)
                continue;
            if (!((f->address ^ g->address) & f->mask & g->mask))
                return fail_at(p, p->iface_line[i], "this subnet overlaps another one on "
                                                    "'%s'; every network needs its own", a, "");
            if (f->lan == g->lan)
                return fail_at(p, p->iface_line[i], "routers '%s' and '%s' share a network, "
                                                    "which is not supported yet", a, b);
            if (!memcmp(f->mac, g->mac, 6))
                return fail_at(p, p->iface_line[i], "'%s' and '%s' have the same MAC address; "
                                                    "set another with 'mac='", a, b);
        }
    }
    for (int i = 0; i < t->device_count; i++) {
        int nats = 0;
        for (int k = 0; k < t->iface_count; k++)
            nats += t->ifaces[k].device == i && t->ifaces[k].nat;
        if (nats > 1)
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
    }
    return 1;
}

int mcf_topology_parse(mcf_topology *t, const char *text)
{
    memset(t, 0, sizeof *t);
    parser *p = calloc(1, sizeof *p);
    if (!p)
        return 0;
    p->t = t;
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
    free(p);
    return ok;
}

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
        ok = mcf_topology_parse(t, text);
    } else {
        snprintf(t->error, sizeof t->error, f ? "this is not a topology file"
                                              : "the file cannot be opened");
    }
    if (f)
        fclose(f);
    free(text);
    return ok;
}
