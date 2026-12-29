/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/move.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/lab.h"

enum { BLOCK = 1 << 20, SPARE_MB = 1024 /* to leave free on the new disk */ };
static const char *const parts[] = {"images", "vms", "networks"};
enum { PARTS = sizeof parts / sizeof *parts };

typedef struct { char *name; int64_t size; int folder; } item; /* the name is relative to the home */
typedef struct {
    mcf_vm_manager *m;
    item *items;
    int count, room, ok;
    int64_t size;
    const char *inside; /* the folder being read, relative to the home */
} contents;

static int ends_with(const char *text, const char *end)
{
    size_t n = strlen(text), k = strlen(end);
    return n >= k && !strcmp(text + n - k, end);
}

/* Lists a file or folder, and everything in that. A folder comes before what is in it. */
static void add_item(const char *name, void *context)
{
    contents *c = context;
    char path[MCF_PATH], inside[MCF_PATH];
    int64_t size = 0;
    if (!c->ok || ends_with(name, ".lock") || ends_with(name, ".sock"))
        return;
    if (!mcf_path(inside, "%s%s%s", c->inside, *c->inside ? "/" : "", name) ||
        !mcf_path(path, "%s/%s", c->m->home, inside)) {
        c->ok = mcf_vm_fail(c->m, "the folder name is too long: %s", c->m->home);
        return;
    }
    mcf_file_kind kind = mcf_file_about(path, &size);
    if (kind != MCF_FILE && kind != MCF_FOLDER) {
        c->ok = mcf_vm_fail(c->m, "%s is a link or a special file, so it cannot be moved. Take it out of the folder first", path);
        return;
    }
    if (c->count == c->room) {
        int room = c->room ? 2 * c->room : 64;
        item *more = realloc(c->items, (size_t)room * sizeof *more);
        if (!more) {
            c->ok = mcf_vm_fail(c->m, "there is not enough memory");
            return;
        }
        c->items = more;
        c->room = room;
    }
    item *x = &c->items[c->count];
    *x = (item){malloc(strlen(inside) + 1), kind == MCF_FILE ? size : 0, kind == MCF_FOLDER};
    if (!x->name) {
        c->ok = mcf_vm_fail(c->m, "there is not enough memory");
        return;
    }
    strcpy(x->name, inside);
    c->count++;
    c->size += x->size;
    if (x->folder) {
        const char *outside = c->inside;
        c->inside = inside;
        if (!mcf_list_dir(path, add_item, c) && c->ok)
            c->ok = mcf_vm_fail(c->m, "cannot read %s", path);
        c->inside = outside;
    }
}

static void read_contents(mcf_vm_manager *m, contents *c)
{
    char path[MCF_PATH];
    *c = (contents){.m = m, .ok = 1, .inside = ""};
    for (int i = 0; i < PARTS; i++)
        if (mcf_path(path, "%s/%s", m->home, parts[i]) && mcf_exists(path))
            add_item(parts[i], c);
}

static void free_contents(contents *c)
{
    for (int i = 0; i < c->count; i++)
        free(c->items[i].name);
    free(c->items);
}

int64_t mcf_move_size(mcf_vm_manager *m, int *files)
{
    contents c;
    read_contents(m, &c);
    int64_t size = c.size;
    *files = 0;
    for (int i = 0; i < c.count; i++)
        *files += !c.items[i].folder;
    free_contents(&c);
    return size;
}

/* --- Keeping others out ---------------------------------------------------- */

typedef struct { mcf_lock **locks; int count; } held;

static void release(held *h)
{
    for (int i = 0; i < h->count; i++)
        mcf_lock_release(h->locks[i]);
    free(h->locks);
    *h = (held){NULL, 0};
}

/* Locks every VM and network, and makes sure that all are off. */
static int hold_all(mcf_vm_manager *m, const contents *c, held *h)
{
    char path[MCF_PATH];
    *h = (held){calloc((size_t)c->count + 1, sizeof *h->locks), 0};
    if (!h->locks)
        return mcf_vm_fail(m, "there is not enough memory");
    for (int i = 0; i < c->count; i++) {
        const char *name = strchr(c->items[i].name, '/');
        int vm = !strncmp(c->items[i].name, "vms/", 4);
        if (!c->items[i].folder || !name || strchr(++name, '/') || (!vm && strncmp(c->items[i].name, "networks/", 9) != 0))
            continue;
        mcf_lock *lock = mcf_path(path, "%s/%s.lock", m->home, c->items[i].name) ? mcf_lock_take(path) : NULL;
        if (!lock)
            return mcf_vm_fail(m, "another command is working on '%s'; try again shortly", name);
        h->locks[h->count++] = lock;
        if (vm ? mcf_vm_get_state(m, name) != MCF_VM_STOPPED : mcf_lab_running(m, name))
            return mcf_vm_fail(m, vm ? "'%s' is running; shut it down first" : "the network '%s' is on; stop it first", name);
    }
    return 1;
}

/* --- Copying --------------------------------------------------------------- */

typedef struct {
    mcf_vm_manager *m;
    const mcf_move_steps *steps;
    int64_t done, total;
    unsigned char *data;
} copying;

/* Finds errors of a disk or cable. It is not meant to stop forgery. */
static uint64_t add_up(uint64_t sum, const unsigned char *data, size_t n)
{
    for (; n >= 8; data += 8, n -= 8) {
        uint64_t x;
        memcpy(&x, data, 8);
        sum = (sum ^ x) * 0x9E3779B97F4A7C15u;
        sum ^= sum >> 29;
    }
    while (n-- > 0)
        sum = (sum ^ *data++) * 0x100000001B3u;
    return sum;
}

static int go_on(copying *c, size_t n)
{
    c->done += (int64_t)n;
    return !c->steps->progress || c->steps->progress(c->steps->context, c->done, c->total) ||
           mcf_vm_fail(c->m, "it was canceled, so everything stays where it was");
}

/* Copies a file, and then reads the copy to compare. */
static int copy_and_check(copying *c, const char *from, const char *to)
{
    uint64_t sum = 0, copied = 0;
    size_t n;
    int fine = 1;
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    if (!in)
        return mcf_vm_fail(c->m, "cannot read %s. Another program may be using it", from);
    int ok = out != NULL;
    while (ok && fine && (n = fread(c->data, 1, BLOCK, in)) > 0) {
        sum = add_up(sum, c->data, n);
        ok = fwrite(c->data, 1, n, out) == n;
        fine = ok && go_on(c, n);
    }
    int unread = ferror(in);
    fclose(in);
    if (out)
        ok = mcf_flush_to_disk(out) && ok;
    if (out && fclose(out) != 0)
        ok = 0;
    if (unread)
        return mcf_vm_fail(c->m, "cannot read %s", from);
    if (!ok)
        return mcf_vm_fail(c->m, "cannot write %s", to);
    if (!fine)
        return 0;
    in = fopen(to, "rb");
    while (in && fine && (n = fread(c->data, 1, BLOCK, in)) > 0) {
        copied = add_up(copied, c->data, n);
        fine = go_on(c, n);
    }
    ok = in && !ferror(in);
    if (in)
        fclose(in);
    if (!fine)
        return 0;
    return (ok && copied == sum) || mcf_vm_fail(c->m, "the copy of %s is not right. The new disk may be damaged", from);
}

/* Deletes what was listed from a folder. Returns how many could not be, and the first of those. */
static int delete_items(const contents *c, const char *home, int only, char first[MCF_PATH])
{
    char path[MCF_PATH];
    int left = 0;
    for (int i = only - 1; i >= 0; i--) {
        if (!mcf_path(path, "%s/%s", home, c->items[i].name) || !mcf_exists(path))
            continue;
        if (!c->items[i].folder)
            mcf_make_writable(path);
        if (!(c->items[i].folder ? mcf_remove_dir(path) : mcf_remove_file(path)) && !left++)
            mcf_path(first, "%s", path);
    }
    return left;
}

static void delete_lock(const char *name, void *context)
{
    char path[MCF_PATH];
    if ((ends_with(name, ".lock") || ends_with(name, ".sock")) && mcf_path(path, "%s/%s", (const char *)context, name))
        mcf_remove_file(path);
}

static void find_any(const char *name, void *context)
{
    if (!ends_with(name, ".lock"))
        *(int *)context = 1;
}

static int enough_space(mcf_vm_manager *m, const char *to, int64_t size)
{
    int64_t space = mcf_free_disk(to), needed = (size >> 20) + SPARE_MB;
    return space >= needed || mcf_vm_fail(m, "there is not enough space for %s: it has %lld GB free, and %lld GB are needed",
                                          to, (long long)(space / 1024), (long long)((needed + 1023) / 1024));
}

/* Makes the new folder and sees whether everything fits there. */
static int prepare(mcf_vm_manager *m, const char *to, int64_t size)
{
    char path[MCF_PATH];
    size_t n = strlen(m->home);
    int used = 0;
    if (!mcf_same_path(m->home, to, n) || (to[n] && to[n] != '/')) {
        for (int i = 0; i < PARTS; i++)
            if (mcf_path(path, "%s/%s", to, parts[i]))
                mcf_list_dir(path, find_any, &used);
    } else {
        return mcf_vm_fail(m, to[n] ? "%s is inside the folder that would be moved" : "everything is in %s already", to);
    }
    if (used)
        return mcf_vm_fail(m, "there are virtual machines, images or networks in %s already", to);
    if (!mcf_make_dirs(to))
        return mcf_vm_fail(m, "cannot create %s", to);
    return enough_space(m, to, size);
}

int mcf_move_home(mcf_vm_manager *m, const char *folder, const mcf_move_steps *steps)
{
    char to[MCF_PATH], from[MCF_PATH], path[MCF_PATH], first[MCF_PATH] = "";
    mcf_vm_manager old = *m;
    contents c;
    held h = {NULL, 0};
    int made = 0;
    if (!mcf_absolute_path(to, folder))
        return mcf_vm_fail(m, "the folder name is too long: %s", folder);
    for (size_t n = strlen(to); n > 1 && to[n - 1] == '/' && to[n - 2] != ':'; n--)
        to[n - 1] = '\0';
    if (!mcf_home_fits(m, to))
        return 0;
    read_contents(m, &c);
    copying work = {m, steps, 0, 2 * c.size, malloc(BLOCK)};
    int existed = mcf_exists(to);
    int ok = c.ok && (work.data || mcf_vm_fail(m, "there is not enough memory")) && hold_all(m, &c, &h);
    if (ok) { /* again, now that nothing changes any more */
        free_contents(&c);
        read_contents(m, &c);
        work.total = 2 * c.size;
        ok = c.ok && prepare(m, to, c.size);
    }
    for (; ok && made < c.count; made++) {
        const item *x = &c.items[made];
        ok = (mcf_path(from, "%s/%s", m->home, x->name) && mcf_path(path, "%s/%s", to, x->name)) ||
             mcf_vm_fail(m, "the folder name is too long: %s", to);
        if (ok && x->folder)
            ok = mcf_make_dirs(path) || mcf_vm_fail(m, "cannot create %s", path);
        else if (ok)
            ok = copy_and_check(&work, from, path) && (!mcf_is_read_only(from) || mcf_make_read_only(path) ||
                                                       mcf_vm_fail(m, "cannot protect %s", path));
    }
    if (ok && steps->use && !steps->use(steps->context, to))
        ok = mcf_vm_fail(m, "the new folder could not be remembered, so everything stays where it was");
    if (!ok) {
        delete_items(&c, to, made, first);
        if (!existed)
            mcf_remove_dir(to);
    } else {
        delete_items(&c, old.home, c.count, first);
        release(&h);
        for (int i = 0; i < PARTS; i++)
            if (mcf_path(path, "%s/%s", old.home, parts[i]))
                mcf_list_dir(path, delete_lock, path);
        int left = delete_items(&c, old.home, c.count, first); /* the folders that held the locks */
        mcf_remove_dir(old.home); /* stays if it holds anything else */
        ok = mcf_vm_manager_open(m, to);
        m->message[ok ? 0 : strlen(m->message)] = '\0';
        if (ok && left)
            mcf_vm_fail(m, "everything was moved, but some old files could not be deleted, such as %s. You can delete them", first);
    }
    release(&h);
    free(work.data);
    free_contents(&c);
    return ok;
}

/* --- One VM ---------------------------------------------------------------- */

int mcf_move_vm(mcf_vm_manager *m, const char *name, const char *folder, const mcf_move_steps *steps)
{
    enum { DISKS = MCF_EXTRA_DISKS + 1 };
    char from[DISKS][MCF_PATH], to[DISKS][MCF_PATH], path[MCF_PATH];
    mcf_vm old, now;
    copying work = {m, steps, 0, 0, NULL};
    int made = 0, new_folder = 0;
    if (!mcf_vm_load(m, name, &old))
        return 0;
    if (!mcf_path(path, "%s/vms/%s.lock", m->home, name))
        return mcf_vm_fail(m, "the folder name is too long: %s", m->home);
    mcf_lock *lock = mcf_lock_take(path);
    if (!lock)
        return mcf_vm_fail(m, "another command is working on '%s'; try again shortly", name);
    int ok = mcf_vm_load(m, name, &old); /* again, now that it does not change any more */
    if (ok && mcf_vm_get_state(m, name) != MCF_VM_STOPPED)
        ok = mcf_vm_fail(m, "'%s' is running; shut it down first", name);
    now = old;
    ok = ok && mcf_vm_choose_store(m, &now, folder);
    if (ok && strlen(now.store) == strlen(old.store) && mcf_same_path(now.store, old.store, strlen(now.store)))
        ok = mcf_vm_fail(m, "the disks of '%s' are there already", name);
    for (unsigned i = 0; ok && i < DISKS; i++) {
        int64_t size = 0;
        from[i][0] = '\0';
        if (i && !old.extra[i - 1])
            continue;
        ok = mcf_vm_disk_path(m, &old, i + 1, from[i]);
        if (ok && mcf_file_about(from[i], &size) != MCF_FILE)
            ok = mcf_vm_fail(m, "disk %u of '%s' is missing: %s", i + 1, name, from[i]);
        work.total += 2 * size;
    }
    if (ok && now.store[0])
        ok = new_folder = mcf_vm_make_store(m, &now);
    ok = ok && enough_space(m, now.store[0] ? now.store : m->home, work.total / 2);
    if (ok && !(work.data = malloc(BLOCK)))
        ok = mcf_vm_fail(m, "there is not enough memory");
    for (; ok && made < DISKS; made++) {
        to[made][0] = '\0';
        if (from[made][0])
            ok = mcf_vm_disk_path(m, &now, (unsigned)made + 1, to[made]) && copy_and_check(&work, from[made], to[made]);
    }
    ok = ok && mcf_vm_link_image(m, &now);
    if (ok && steps->use && !steps->use(steps->context, now.store))
        ok = mcf_vm_fail(m, "it was not wanted any more, so everything stays where it was");
    ok = ok && mcf_vm_save(m, &now);
    /* From here on, the new files are the VM's disks, and the old ones only take space. */
    const char *left = NULL;
    for (int i = 0; i < (ok ? DISKS : made); i++) {
        const char *file = ok ? from[i] : to[i];
        if (file[0] && !mcf_remove_file(file))
            left = file;
    }
    if (ok && old.store[0] && !mcf_remove_dir(old.store) && !left)
        left = old.store;
    if (!ok && new_folder)
        mcf_remove_dir(now.store);
    if (ok) {
        m->message[0] = '\0';
        if (left)
            mcf_vm_fail(m, "the disks were moved, but this could not be deleted: %s. You can delete it", left);
    }
    mcf_lock_release(lock);
    free(work.data);
    return ok;
}
