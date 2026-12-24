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

enum { START_MS = 10000, STOP_MS = 5000, ANSWER_MS = 3000 };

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

static void remove_socket(const char *name, void *context)
{
    size_t n = strlen(name);
    char path[MCF_PATH];
    if (n > 5 && !strcmp(name + n - 5, ".sock") && mcf_path(path, "%s/%s", (char *)context, name))
        mcf_remove_file(path);
}

/* Copies a topology for a network to run from. The metrics files it uses are
 * copied too, and the copy refers to those. */
static int copy_topology(mcf_vm_manager *m, const char *file, const char *id, const mcf_topology *t)
{
    char path[MCF_PATH], line[1100], name[32];
    int count = 0, ok = 1;
    for (int i = 0; ok && i < t->metrics_count; i++) {
        snprintf(name, sizeof name, "%d.metrics", i + 1);
        ok = lab_path(m, path, id, name) &&
             (mcf_copy_file(t->metrics[i], path) || mcf_vm_fail(m, "cannot copy %s", t->metrics[i]));
    }
    char final[MCF_PATH];
    if (!ok || !lab_path(m, final, id, "active.topology") || !lab_path(m, path, id, "new.topology"))
        return 0;
    FILE *in = fopen(file, "rb"), *out = fopen(path, "wb");
    while (in && out && fgets(line, sizeof line, in)) {
        char *s = line + strspn(line, " \t"), *first = strchr(s, '|');
        char *second = first ? strchr(first + 1, '|') : NULL;
        if (!strncmp(s, "-metrics", 8) && second)
            fprintf(out, "-metrics|%d.metrics%s", ++count, second);
        else
            fputs(line, out);
    }
    ok = in && out && !ferror(in) && !ferror(out);
    if (in)
        fclose(in);
    if (out)
        ok = fclose(out) == 0 && ok;
    if (ok && mcf_exists(final))
        ok = mcf_remove_file(final);
    ok = ok && mcf_rename(path, final);
    return ok || mcf_vm_fail(m, "cannot write %s", path);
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

int mcf_lab_open(mcf_vm_manager *m, const char *file, char id[MCF_NAME])
{
    char folder[MCF_PATH], path[MCF_PATH];
    mcf_topology *t = malloc(sizeof *t);
    mcf_lock *lock = NULL;
    int ok = t && mcf_lab_id(m, file, id) &&
             (mcf_topology_load(t, file) || mcf_vm_fail(m, "%s: %s", file, t->error)) &&
             lab_path(m, folder, id, "") && lab_path(m, path, id, "control.sock");
    if (ok && strlen(path) > 100)
        ok = mcf_vm_fail(m, "the path %s is too long; use a shorter home folder", path);
    ok = ok && ((mcf_path(path, "%s/networks", m->home) && mcf_make_dirs(path)) ||
                mcf_vm_fail(m, "cannot create %s", path)) &&
         (lock = lock_lab(m, id)) != NULL &&
         (mcf_make_dirs(folder) || mcf_vm_fail(m, "cannot create %s", folder)) &&
         copy_topology(m, file, id, t);
    mcf_lock_release(lock);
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
               !strcmp(name, "network.log") || (n > 5 && !strcmp(name + n - 5, ".sock")) ||
               (n > 8 && !strcmp(name + n - 8, ".metrics"));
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
