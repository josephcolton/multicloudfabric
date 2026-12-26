/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/measurements.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/lab.h"
#include "network/replay.h"

enum { STAMP = MCF_REPLAY_TIME - 1, LONGEST_RTT_MS = 120000 };

typedef struct { int64_t minutes; char name[256]; } measured_file;
typedef struct { measured_file *all; int count, limit, too_many, failed; } file_list;

/* The time in a file's name, wherever it is. */
static int64_t time_in(const char *name, size_t n)
{
    char stamp[MCF_REPLAY_TIME];
    for (size_t i = 0; i + STAMP <= n; i++) {
        memcpy(stamp, name + i, STAMP);
        stamp[STAMP] = '\0';
        const int64_t minutes = mcf_replay_minutes(stamp);
        if (minutes != MCF_NO_TIME)
            return minutes;
    }
    return MCF_NO_TIME;
}

static void add_file(const char *name, void *context)
{
    file_list *l = context;
    const char *dot = strrchr(name, '.');
    if (!dot || (strcmp(dot, ".metrics") != 0 && strcmp(dot, ".data") != 0) || strlen(name) >= sizeof l->all->name)
        return;
    const int64_t minutes = time_in(name, (size_t)(dot - name));
    if (minutes == MCF_NO_TIME)
        return;
    if (l->count == 2 * MCF_MOST_STEPS) {
        l->too_many = 1;
        return;
    }
    if (l->count == l->limit) {
        const int limit = l->limit ? 2 * l->limit : 256;
        measured_file *more = realloc(l->all, (size_t)limit * sizeof *more);
        if (!more) {
            l->failed = 1;
            return;
        }
        l->all = more;
        l->limit = limit;
    }
    l->all[l->count].minutes = minutes;
    strcpy(l->all[l->count++].name, name);
}

/* By time. If both kinds of file are there, .metrics comes last, and counts. */
static int compare_files(const void *a, const void *b)
{
    const measured_file *x = a, *y = b;
    return x->minutes != y->minutes ? (x->minutes < y->minutes ? -1 : 1) : strcmp(strrchr(x->name, '.'), strrchr(y->name, '.'));
}

/* Regions by their name, for a few million lines. */
typedef struct { const char *name; int iface; } region;
static int compare_regions(const void *a, const void *b) { return strcmp(((const region *)a)->name, ((const region *)b)->name); }

typedef struct {
    const mcf_topology *t;
    region regions[MCF_MAX_REGIONS];
    int region_count, *pair_of; /* [from][to], by mcf_iface.region */
    mcf_recording *r;
    uint8_t *found;
} reader;

static int find_region(const reader *x, const char *name)
{
    const region key = {name, 0}, *found = bsearch(&key, x->regions, (size_t)x->region_count, sizeof key, compare_regions);
    return found ? found->iface : -1;
}

static int read_file(mcf_vm_manager *m, reader *x, const char *folder, const measured_file *file, int step, mcf_measurements *out)
{
    char path[MCF_PATH], line[1024];
    int edges = 0, number = 0, ok = 1;
    FILE *f = mcf_path(path, "%s/%s", folder, file->name) ? fopen(path, "rb") : NULL;
    if (!f)
        return mcf_vm_fail(m, "cannot read %s", file->name);
    while (ok && fgets(line, sizeof line, f)) {
        number++;
        if (line[0] == '[') {
            edges = !strncmp(line, "[edges]", 7);
            continue;
        }
        char *to = edges ? strchr(line, '|') : NULL, *values = to ? strchr(to + 1, '|') : NULL;
        if (!values)
            continue;
        *to++ = *values++ = '\0';
        const int a = find_region(x, line), b = a < 0 ? -1 : find_region(x, to);
        if (b < 0)
            continue;
        const int pair = x->pair_of[x->t->ifaces[a].region * MCF_MAX_REGIONS + x->t->ifaces[b].region];
        if (pair < 0)
            continue;
        const char *delay = !strncmp(values, "delay=", 6) ? values : strstr(values, ",delay=");
        if (!delay)
            continue;
        char *end;
        const char *text = strchr(delay, '=') + 1;
        const double ms = strtod(text, &end);
        if (end == text || !strchr(",\r\n", *end) || !(ms >= 0 && ms <= LONGEST_RTT_MS)) {
            ok = mcf_vm_fail(m, "line %d of %s has a delay that is not valid", number, file->name);
        } else if (ms > 0) { /* no region is at the place of another, so 0 was not measured */
            const double us = ms * 1000 / 2 + 0.5;
            x->r->delays_us[(size_t)step * (size_t)x->r->pair_count + (size_t)pair] = us < 1 ? 1 : (uint32_t)us;
            x->found[pair] = 1;
            out->least_ms = out->least_ms > 0 && out->least_ms < ms ? out->least_ms : ms;
            out->most_ms = out->most_ms > ms ? out->most_ms : ms;
        }
    }
    if (ok && ferror(f))
        ok = mcf_vm_fail(m, "cannot read %s", file->name);
    fclose(f);
    return ok;
}

static int read_all(mcf_vm_manager *m, reader *x, const char *folder, const file_list *l, mcf_measurements *out)
{
    const mcf_topology *t = x->t;
    int pairs = 0;
    for (int i = 0; i < MCF_MAX_REGIONS * MCF_MAX_REGIONS; i++)
        x->pair_of[i] = -1;
    for (int i = 0; i < t->iface_count; i++)
        if (t->devices[t->ifaces[i].device].type == MCF_BACKBONE) {
            const mcf_iface *far = &t->ifaces[mcf_topology_peer(t, i)];
            x->regions[x->region_count++] = (region){t->devices[far->device].name, i};
            for (int k = 0; k < t->iface_count; k++)
                if (k != i && t->ifaces[k].device == t->ifaces[i].device)
                    x->pair_of[t->ifaces[i].region * MCF_MAX_REGIONS + t->ifaces[k].region] = pairs++;
        }
    qsort(x->regions, (size_t)x->region_count, sizeof *x->regions, compare_regions);
    if (!pairs)
        return mcf_vm_fail(m, "this network has no cloud with two regions");
    x->found = calloc((size_t)pairs, 1);
    x->r = mcf_recording_new(pairs, l->count);
    if (!x->found || !x->r)
        return mcf_vm_fail(m, "these are too many measurements for this computer's memory");
    for (int a = 0; a < x->region_count; a++)
        for (int b = 0; b < x->region_count; b++) {
            const int pair = x->pair_of[t->ifaces[x->regions[a].iface].region * MCF_MAX_REGIONS + t->ifaces[x->regions[b].iface].region];
            if (pair < 0)
                continue;
            strcpy(x->r->pairs[pair].from, x->regions[a].name);
            strcpy(x->r->pairs[pair].to, x->regions[b].name);
        }
    for (int i = 0; i < l->count; i++) {
        x->r->minutes[i] = l->all[i].minutes;
        out->gaps += i && l->all[i].minutes - l->all[i - 1].minutes > 60;
        if (!read_file(m, x, folder, &l->all[i], i, out))
            return 0;
        /* What was not measured stays as it was. */
        uint32_t *now = &x->r->delays_us[(size_t)i * (size_t)pairs];
        for (int p = 0; p < pairs; p++)
            if (!now[p] && x->found[p]) {
                now[p] = now[p - pairs];
                out->kept++;
            }
    }
    out->files = l->count;
    out->first = l->all[0].minutes;
    out->last = l->all[l->count - 1].minutes;
    for (int p = 0; p < pairs; p++)
        out->pairs += x->found[p];
    out->missing_pairs = pairs - out->pairs;
    return out->pairs || mcf_vm_fail(m, "none of the files has a delay between regions of this network");
}

/* Leaves out the pairs that no file has. */
static void shrink(reader *x)
{
    mcf_recording *r = x->r;
    int kept = 0;
    size_t to = 0;
    for (int s = 0; s < r->step_count; s++)
        for (int p = 0; p < r->pair_count; p++)
            if (x->found[p])
                r->delays_us[to++] = r->delays_us[(size_t)s * (size_t)r->pair_count + (size_t)p];
    for (int p = 0; p < r->pair_count; p++)
        if (x->found[p])
            r->pairs[kept++] = r->pairs[p];
    r->pair_count = kept;
}

static void read_state(void *context, char *line)
{
    if (!strncmp(line, "replay|", 7))
        snprintf(context, 16, "%.*s", (int)strcspn(line + 7, "|"), line + 7);
}

int mcf_measurements_load(mcf_vm_manager *m, const char *id, const char *folder, mcf_measurements *out)
{
    char path[MCF_PATH], part[MCF_PATH], state[16] = "";
    file_list l = {0};
    memset(out, 0, sizeof *out);
    mcf_topology *t = malloc(sizeof *t);
    reader *x = calloc(1, sizeof *x);
    int ok = t && x && (x->pair_of = malloc(MCF_MAX_REGIONS * MCF_MAX_REGIONS * sizeof *x->pair_of)) != NULL;
    if (!ok)
        mcf_vm_fail(m, "there is not enough memory");
    ok = ok && mcf_lab_load(m, id, t);
    if (ok && mcf_lab_running(m, id) && mcf_lab_request(m, id, "replay", read_state, state) &&
        strcmp(state, "none") != 0 && strcmp(state, "ready") != 0)
        ok = mcf_vm_fail(m, "stop the replay first");
    if (ok) {
        mcf_list_dir(folder, add_file, &l);
        if (l.failed || l.too_many)
            ok = mcf_vm_fail(m, l.failed ? "there is not enough memory" : "the folder has too many files");
        else if (!l.count)
            ok = mcf_vm_fail(m, "%s has no files like summary-20250202-0500.metrics, with the time in their name", folder);
    }
    if (ok) {
        int count = 0;
        qsort(l.all, (size_t)l.count, sizeof *l.all, compare_files);
        for (int i = 0; i < l.count; i++) { /* one for each time */
            if (count && l.all[count - 1].minutes == l.all[i].minutes)
                count--;
            if (count != i)
                l.all[count] = l.all[i];
            count++;
        }
        l.count = count;
        x->t = t;
        ok = read_all(m, x, folder, &l, out);
    }
    if (ok) {
        shrink(x);
        ok = mcf_path(path, "%s/networks/%s/replay.rtt", m->home, id) && mcf_path(part, "%s/networks/%s/replay.new", m->home, id);
        if (ok && (!mcf_recording_write(x->r, part) || !mcf_replace_file(part, path))) {
            mcf_remove_file(part);
            ok = mcf_vm_fail(m, "cannot write %s", path);
        }
        if (ok && mcf_lab_running(m, id))
            ok = mcf_lab_request(m, id, "replay|load", NULL, NULL);
    }
    if (x) {
        mcf_recording_free(x->r);
        free(x->found);
        free(x->pair_of);
    }
    free(l.all);
    free(x);
    free(t);
    return ok;
}
