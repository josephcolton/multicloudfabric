/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/lab.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/net.h"

#ifdef _WIN32
#define DAEMON "mcfabricd.exe"
#else
#define DAEMON "mcfabricd"
#endif

enum { START_MS = 10000, STOP_MS = 5000, ANSWER_MS = 5000, PINGS = 4, PING_MS = 200, HOPS = 30,
       SILENT_HOPS = 3 };

static int lab_path(mcf_vm_manager *m, char out[MCF_PATH], const char *id, const char *file)
{
    if (!mcf_path(out, "%s/networks/%s%s%s", m->home, id, *file ? "/" : "", file))
        return mcf_vm_fail(m, "the folder name is too long: %s", m->home);
    return 1;
}

int mcf_lab_id(mcf_vm_manager *m, const char *file, char id[MCF_NAME])
{
    const char *name = file;
    for (const char *p = file; *p; p++)
        if (*p == '/' || *p == '\\')
            name = p + 1;
    const char *dot = strrchr(name, '.');
    size_t n = dot ? (size_t)(dot - name) : strlen(name);
    if (n < MCF_NAME) {
        for (size_t i = 0; i < n; i++)
            id[i] = (char)tolower((unsigned char)name[i]);
        id[n] = '\0';
        if (mcf_valid_name(m, id))
            return 1;
    }
    return mcf_vm_fail(m, "rename '%s': a topology's file name may have up to %d letters, "
                          "digits and hyphens, then .topology", name, MCF_NAME - 1);
}

int mcf_lab_load(mcf_vm_manager *m, const char *id, mcf_topology *t)
{
    char path[MCF_PATH];
    if (!mcf_valid_name(m, id) || !lab_path(m, path, id, "active.topology"))
        return 0;
    if (!mcf_exists(path))
        return mcf_vm_fail(m, "there is no network '%s'; open its topology file first", id);
    return mcf_topology_load(t, path) ? 1 : mcf_vm_fail(m, "%s: %s", path, t->error);
}

static mcf_socket connect_lab(mcf_vm_manager *m, const char *id)
{
    char path[MCF_PATH];
    return lab_path(m, path, id, "control.sock") ? mcf_net_connect_file(path) : MCF_NO_SOCKET;
}

int mcf_lab_running(mcf_vm_manager *m, const char *id)
{
    mcf_socket s = connect_lab(m, id);
    mcf_net_close(s);
    return s != MCF_NO_SOCKET;
}

int mcf_lab_request(mcf_vm_manager *m, const char *id, const char *request, mcf_lab_line line,
                    void *context)
{
    char text[8192]; /* longer than any request, or line of an answer */
    size_t used = 0;
    if (!mcf_valid_name(m, id))
        return 0;
    mcf_socket s = connect_lab(m, id);
    if (s == MCF_NO_SOCKET)
        return mcf_vm_fail(m, "the network '%s' is not running", id);
    int n = snprintf(text, sizeof text, "%s\n", request);
    int ok = mcf_net_send(s, text, (size_t)n) == n;
    int64_t deadline = mcf_clock_ms() + ANSWER_MS;
    for (;;) {
        mcf_pollfd fd = {.fd = s, .events = POLLIN};
        int64_t left = deadline - mcf_clock_ms();
        if (!ok || left <= 0 || used == sizeof text - 1) {
            ok = 0;
            break;
        }
        if (mcf_net_poll(&fd, 1, (int)left) <= 0)
            continue;
        n = mcf_net_receive(s, text + used, sizeof text - 1 - used);
        if (n == MCF_IO_CLOSED)
            break; /* the end of the answer */
        if (n <= 0)
            continue;
        used += (size_t)n;
        text[used] = '\0';
        for (char *end; (end = strchr(text, '\n')) != NULL;) {
            *end = '\0';
            if (!strncmp(text, "error|", 6))
                ok = mcf_vm_fail(m, "%s", text + 6);
            else if (line)
                line(context, text);
            used -= (size_t)(end + 1 - text);
            memmove(text, end + 1, used + 1);
        }
        if (!ok)
            goto done;
    }
    if (!ok)
        mcf_vm_fail(m, "the network '%s' is not responding", id);
done:
    mcf_net_close(s);
    return ok;
}

typedef struct { char kind[16], from[16]; double ms; int code; } answer;

static void read_answer(void *context, char *line)
{
    answer *a = context;
    if (sscanf(line, "probe|%15[a-z]|%15[0-9.]|%lf|%d", a->kind, a->from, &a->ms, &a->code) == 4)
        a->ms /= 1000;
}

static const char *reason(int code)
{
    return code == 0 ? "there is no way to that network" : code == 1 ? "nobody has that address" :
           code == 3 ? "nothing listens there" : code == 4 ? "the packet is too big" :
           code == 13 ? "it is not allowed to go there" : "it cannot be reached";
}

int mcf_lab_test(mcf_vm_manager *m, const char *id, const char *from, const char *to, mcf_lab_tool tool,
                 int port, mcf_lab_result line, void *context)
{
    char request[300], text[200];
    int answered = 0, silent = 0, trace = tool == MCF_TRACE, tcp = tool == MCF_TCP_PING;
    if (strpbrk(from, "|\n") || strpbrk(to, "|\n") || strlen(from) + strlen(to) > 200)
        return mcf_vm_fail(m, "'%s' is not an address or a device", to);
    for (int i = 1; i <= (trace ? HOPS : PINGS); i++) {
        answer a = {"timeout", "", 0, 0};
        snprintf(request, sizeof request, "%s|%s|%s|%d", tcp ? "tcp" : "probe", from, to, tcp ? port : trace ? i : 64);
        /* While finding the way, ask twice: a link may lose packets, and the first
         * answer can take longer because routers look for each other's MAC. */
        for (int k = 0; k < (trace ? 2 : 1); k++) {
            answer next = {"timeout", "", 0, 0};
            if (!mcf_lab_request(m, id, request, read_answer, &next))
                return 0;
            if (strcmp(next.kind, "timeout") != 0)
                a = next;
        }
        int reply = !strcmp(a.kind, "reply"), expired = !strcmp(a.kind, "expired");
        int unreachable = !strcmp(a.kind, "unreachable"), closed = !strcmp(a.kind, "refused");
        if (tcp && (reply || closed))
            snprintf(text, sizeof text, "Reply from %s:%d in %.1f ms: %s", a.from, port, a.ms, closed ? "closed" : "open");
        else if (!reply && !expired && !unreachable)
            snprintf(text, sizeof text, trace ? "%2d  no answer" : "No answer", i);
        else if (trace)
            snprintf(text, sizeof text, "%2d  %-15s  %.1f ms%s%s", i, a.from, a.ms, unreachable ? "  " : "",
                     unreachable ? reason(a.code) : "");
        else if (reply)
            snprintf(text, sizeof text, "Reply from %s in %.1f ms", a.from, a.ms);
        else
            snprintf(text, sizeof text, "%s says: %s", a.from, expired ? "too many routers on the way" : reason(a.code));
        answered |= reply || closed; /* a closed port is an answer too */
        silent = reply || expired || unreachable ? 0 : silent + 1;
        if (!line(context, text) || (trace && (reply || unreachable || silent == SILENT_HOPS)))
            break;
        if (!trace && i < PINGS)
            mcf_sleep(PING_MS);
    }
    return answered || mcf_vm_fail(m, "%s did not answer", to);
}

static void remove_socket(const char *name, void *context)
{
    size_t n = strlen(name);
    char path[MCF_PATH];
    if (n > 5 && !strcmp(name + n - 5, ".sock") && mcf_path(path, "%s/%s", (char *)context, name))
        mcf_remove_file(path);
}

/* Puts a new.topology that is complete in place of the one before. */
static int use_new_topology(mcf_vm_manager *m, const char *id)
{
    char path[MCF_PATH], final[MCF_PATH];
    if (!lab_path(m, final, id, "active.topology") || !lab_path(m, path, id, "new.topology"))
        return 0;
    int ok = (!mcf_exists(final) || mcf_remove_file(final)) && mcf_rename(path, final);
    return ok || mcf_vm_fail(m, "cannot write %s", final);
}

/* Copies a topology for a network to run from. The metrics and egress files it uses
 * are copied too, and the copy refers to those. */
static int copy_topology(mcf_vm_manager *m, const char *file, const char *id, const mcf_topology *t)
{
    char path[MCF_PATH], line[1100], name[32];
    int count = 0, prices = 0, ok = 1;
    for (int i = 0; ok && i < t->prices_count; i++) {
        snprintf(name, sizeof name, "%d.egress", i + 1);
        ok = lab_path(m, path, id, name) &&
             (mcf_copy_file(t->prices[i], path) || mcf_vm_fail(m, "cannot copy %s", t->prices[i]));
    }
    for (int i = 0; ok && i < t->metrics_count; i++) {
        snprintf(name, sizeof name, "%d.metrics", i + 1);
        ok = lab_path(m, path, id, name) &&
             (mcf_copy_file(t->metrics[i], path) || mcf_vm_fail(m, "cannot copy %s", t->metrics[i]));
    }
    if (!ok || !lab_path(m, path, id, "new.topology"))
        return 0;
    FILE *in = fopen(file, "rb"), *out = fopen(path, "wb");
    while (in && out && fgets(line, sizeof line, in)) {
        char *s = line + strspn(line, " \t"), *first = strchr(s, '|');
        char *second = first ? strchr(first + 1, '|') : NULL;
        if (!strncmp(s, "-metrics", 8) && second)
            fprintf(out, "-metrics|%d.metrics%s", ++count, second);
        else if (!strncmp(s, "-egress", 7) && first)
            fprintf(out, "-egress|%d.egress\n", ++prices);
        else
            fputs(line, out);
    }
    ok = in && out && !ferror(in) && !ferror(out);
    if (in)
        fclose(in);
    if (out)
        ok = fclose(out) == 0 && ok;
    return ok ? use_new_topology(m, id) : mcf_vm_fail(m, "cannot write %s", path);
}

/* Prevents two programs from changing a network at once, or changing it while
 * it runs. */
static mcf_lock *lock_lab(mcf_vm_manager *m, const char *id)
{
    char path[MCF_PATH], name[MCF_NAME + 8];
    snprintf(name, sizeof name, "%s.lock", id);
    if (!mcf_valid_name(m, id) || !lab_path(m, path, name, ""))
        return NULL;
    mcf_lock *lock = mcf_lock_take(path);
    if (!lock) {
        mcf_vm_fail(m, "something else is working on the network '%s'; try again shortly", id);
    } else if (mcf_lab_running(m, id)) {
        mcf_vm_fail(m, "the network '%s' is running; stop it first", id);
        mcf_lock_release(lock);
        lock = NULL;
    }
    return lock;
}

/* Makes a network's folder and locks it, so that its topology can be replaced. */
static mcf_lock *prepare_lab(mcf_vm_manager *m, const char *id)
{
    char folder[MCF_PATH], path[MCF_PATH];
    mcf_lock *lock = NULL;
    int ok = lab_path(m, folder, id, "") && lab_path(m, path, id, "control.sock");
    if (ok && strlen(path) > 100)
        ok = mcf_vm_fail(m, "the path %s is too long; use a shorter home folder", path);
    ok = ok && ((mcf_path(path, "%s/networks", m->home) && mcf_make_dirs(path)) ||
                mcf_vm_fail(m, "cannot create %s", path)) &&
         (lock = lock_lab(m, id)) != NULL &&
         (mcf_make_dirs(folder) || mcf_vm_fail(m, "cannot create %s", folder));
    if (!ok && lock) {
        mcf_lock_release(lock);
        lock = NULL;
    }
    return lock;
}

int mcf_lab_open(mcf_vm_manager *m, const char *file, char id[MCF_NAME])
{
    mcf_topology *t = malloc(sizeof *t);
    mcf_lock *lock = NULL;
    int ok = t && mcf_lab_id(m, file, id) &&
             (mcf_topology_load(t, file) || mcf_vm_fail(m, "%s: %s", file, t->error)) &&
             (lock = prepare_lab(m, id)) != NULL && copy_topology(m, file, id, t);
    mcf_lock_release(lock);
    free(t);
    return ok;
}

int mcf_lab_save(mcf_vm_manager *m, const char *id, const char *text)
{
    char path[MCF_PATH];
    mcf_topology *t = malloc(sizeof *t);
    mcf_lock *lock = NULL;
    FILE *out = NULL;
    int ok = t && mcf_valid_name(m, id) && (mcf_topology_parse(t, text) || mcf_vm_fail(m, "%s", t->error)) &&
             ((!t->metrics_count && !t->prices_count) || mcf_vm_fail(m, "a network with metrics or egress files cannot be saved here")) &&
             (lock = prepare_lab(m, id)) != NULL && lab_path(m, path, id, "new.topology");
    if (ok) {
        out = fopen(path, "wb");
        ok = out && fputs(text, out) >= 0;
        if (out)
            ok = fclose(out) == 0 && ok;
        ok = ok ? use_new_topology(m, id) : mcf_vm_fail(m, "cannot write %s", path);
    }
    mcf_lock_release(lock);
    free(t);
    return ok;
}

enum { MOST_KEPT = MCF_MAX_ROUTES + MCF_MAX_RULES + MCF_MAX_DEVICES };
typedef struct { int count, bad; struct { char router[MCF_DEVICE_NAME], line[200]; } list[MOST_KEPT]; } keep_book;

/* Such as "keep|r1|-route|default|10.0.12.2". */
static void read_kept(void *context, char *line)
{
    keep_book *b = context;
    int at = 0;
    if (b->count == MOST_KEPT || sscanf(line, "keep|%40[^|]|%n", b->list[b->count].router, &at) != 1 || !at ||
        line[at] != '-' || strlen(line + at) >= sizeof b->list[0].line)
        b->bad = 1;
    else
        strcpy(b->list[b->count++].line, line + at);
}

static int is_kept(const char *s)
{
    static const char *const kinds[] = {"-route", "-rule", "-otherwise"};
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        const size_t n = strlen(kinds[i]);
        if (!strncmp(s, kinds[i], n) && (s[n] == '|' || s[n] == ' ' || s[n] == '\t'))
            return 1;
    }
    return 0;
}

/* Another program may be reading the old file at this moment, which prevents it on Windows. */
static int replace_soon(const char *from, const char *to)
{
    for (int tries = 0; tries < 20; tries++) {
        if (mcf_replace_file(from, to))
            return 1;
        mcf_sleep(50);
    }
    return 0;
}

/* Only the routes and firewall rules are replaced, right behind the name of their router. The running network
 * has read the file already, so this does not disturb it. */
int mcf_lab_keep(mcf_vm_manager *m, const char *id)
{
    char name[MCF_NAME + 8], path[MCF_PATH], final[MCF_PATH], line[1100], first[MCF_DEVICE_NAME + 1];
    keep_book *book = calloc(1, sizeof *book);
    mcf_topology *t = malloc(sizeof *t);
    mcf_lock *lock = NULL;
    snprintf(name, sizeof name, "%.*s.lock", MCF_NAME - 1, id);
    int ok = book && t && mcf_valid_name(m, id) && lab_path(m, path, name, "") &&
             (mcf_lab_running(m, id) || mcf_vm_fail(m, "the network '%s' is not running", id)) &&
             ((lock = mcf_lock_take(path)) != NULL || mcf_vm_fail(m, "something else is working on the network '%s'; try again shortly", id)) &&
             mcf_lab_request(m, id, "keep", read_kept, book) && (!book->bad || mcf_vm_fail(m, "the network '%s' gave a wrong answer", id)) &&
             lab_path(m, final, id, "active.topology") && lab_path(m, path, id, "new.topology");
    FILE *in = ok ? fopen(final, "rb") : NULL, *out = in ? fopen(path, "wb") : NULL;
    int routers = 0;
    while (in && out && fgets(line, sizeof line, in)) {
        const char *s = line + strspn(line, " \t"), *end = strchr(line, '\n') ? "" : "\n";
        if (s[0] == '[')
            routers = !strncmp(s, "[routers]", 9);
        if (is_kept(s))
            continue;
        const size_t n = strcspn(s, "| \t\r\n#");
        fputs(line, out);
        if (!routers || !n || n >= sizeof first || s[0] == '-' || s[0] == '[')
            continue;
        memcpy(first, s, n);
        first[n] = '\0';
        for (int i = 0; i < book->count; i++)
            if (!strcmp(book->list[i].router, first)) {
                fprintf(out, "%s%s\n", end, book->list[i].line);
                end = "";
            }
    }
    int written = in && out && !ferror(in) && !ferror(out);
    if (in)
        fclose(in);
    if (out)
        written = fclose(out) == 0 && written;
    ok = ok && ((written && mcf_topology_load(t, path) && replace_soon(path, final)) ||
                mcf_vm_fail(m, "the changes could not be kept in %s", final));
    mcf_lock_release(lock);
    free(book);
    free(t);
    return ok;
}

int mcf_lab_run(mcf_vm_manager *m, const char *id)
{
    char folder[MCF_PATH], here[MCF_PATH], program[MCF_PATH], log[MCF_PATH], text[1024];
    mcf_topology *t = malloc(sizeof *t);
    int ok = t && mcf_lab_load(m, id, t);
    free(t);
    if (!ok || !lab_path(m, folder, id, "") || !lab_path(m, log, id, "network.log"))
        return 0;
    if (!mcf_program_folder(here) || !mcf_path(program, "%s/%s", here, DAEMON) || !mcf_exists(program))
        return mcf_vm_fail(m, "%s is missing; it must be next to this program", DAEMON);
    mcf_lock *lock = lock_lab(m, id);
    if (!lock)
        return 0;
    mcf_list_dir(folder, remove_socket, folder);
    const char *argv[] = {program, NULL};
    mcf_process *p = mcf_spawn(argv, folder, log);
    if (!p) {
        mcf_lock_release(lock);
        return mcf_vm_fail(m, "cannot start %s", program);
    }
    int64_t deadline = mcf_clock_ms() + START_MS;
    while (!(ok = mcf_lab_running(m, id)) && mcf_process_running(p) && mcf_clock_ms() < deadline)
        mcf_sleep(20);
    if (!ok) {
        if (mcf_process_running(p))
            mcf_process_kill(p);
        mcf_read_text(log, text, sizeof text);
        mcf_vm_fail(m, "the network stopped at once: %s", text[0] ? text : "no reason was given");
    }
    mcf_process_release(p);
    mcf_lock_release(lock);
    return ok;
}

int mcf_lab_start(mcf_vm_manager *m, const char *file, char id[MCF_NAME])
{
    return mcf_lab_open(m, file, id) && mcf_lab_run(m, id);
}

typedef struct { mcf_vm_manager *m; const char *id; int unplug, ok; } vm_visit;

/* Checks that a network's VMs are off, or unplugs them. */
static void visit_vm(const char *name, void *context)
{
    vm_visit *v = context;
    mcf_vm vm;
    size_t n = strlen(v->id);
    if (!v->ok || !mcf_vm_load(v->m, name, &vm) || strncmp(vm.net, v->id, n) || vm.net[n] != '/')
        return;
    if (v->unplug)
        v->ok = mcf_vm_set_net(v->m, name, "nat");
    else if (mcf_vm_get_state(v->m, name) != MCF_VM_STOPPED)
        v->ok = mcf_vm_fail(v->m, "'%s' is connected to it and running; shut it down first", name);
}

static void remove_lab_file(const char *name, void *context)
{
    size_t n = strlen(name);
    char path[MCF_PATH];
    int ours = !strcmp(name, "active.topology") || !strcmp(name, "new.topology") ||
               !strcmp(name, "network.log") || !strcmp(name, "replay.rtt") || !strcmp(name, "replay.new") || (n > 5 && !strcmp(name + n - 5, ".sock")) ||
               (n > 8 && !strcmp(name + n - 8, ".metrics")) || (n > 7 && !strcmp(name + n - 7, ".egress"));
    if (ours && mcf_path(path, "%s/%s", (char *)context, name))
        mcf_remove_file(path);
}

int mcf_lab_delete(mcf_vm_manager *m, const char *id)
{
    char folder[MCF_PATH], path[MCF_PATH], vms[MCF_PATH];
    if (!mcf_valid_name(m, id) || !lab_path(m, folder, id, "") || !lab_path(m, path, id, "active.topology"))
        return 0;
    if (!mcf_exists(path))
        return mcf_vm_fail(m, "there is no network '%s'", id);
    mcf_lock *lock = lock_lab(m, id);
    vm_visit v = {m, id, 0, lock != NULL};
    if (v.ok && mcf_path(vms, "%s/vms", m->home)) {
        mcf_list_dir(vms, visit_vm, &v);
        v.unplug = 1;
        mcf_list_dir(vms, visit_vm, &v);
    }
    if (v.ok) {
        mcf_list_dir(folder, remove_lab_file, folder);
        mcf_remove_dir(folder); /* stays if it holds anything else */
        v.ok = !mcf_exists(path) || mcf_vm_fail(m, "cannot delete %s", path);
    }
    mcf_lock_release(lock);
    return v.ok;
}

int mcf_lab_stop(mcf_vm_manager *m, const char *id)
{
    if (!mcf_lab_request(m, id, "stop", NULL, NULL))
        return 0;
    int64_t deadline = mcf_clock_ms() + STOP_MS;
    while (mcf_lab_running(m, id)) {
        if (mcf_clock_ms() > deadline)
            return mcf_vm_fail(m, "the network '%s' did not stop", id);
        mcf_sleep(50);
    }
    return 1;
}

int mcf_lab_attach(mcf_vm_manager *m, const char *id, const char *host, const char *vm)
{
    char net[sizeof ((mcf_vm *)0)->net];
    mcf_topology *t = malloc(sizeof *t);
    int ok = t && mcf_lab_load(m, id, t);
    int i = ok ? mcf_topology_find(t, host) : -1;
    if (ok && (i < 0 || t->devices[t->ifaces[i].device].type != MCF_HOST))
        ok = mcf_vm_fail(m, "'%s' is not a host interface in '%s'", host, id);
    if (ok) {
        snprintf(net, sizeof net, "%s/%s.%s", id, t->devices[t->ifaces[i].device].name,
                 t->ifaces[i].name);
        ok = mcf_vm_set_net(m, vm, net);
    }
    free(t);
    return ok;
}
