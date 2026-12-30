/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "virtualization/usb.h"

#include <stdlib.h>
#include <string.h>

#include "common/sha256.h"
#include "virtualization/qmp.h"

enum { MOST_GB = 16, SPARE_MB = 1024, WAIT_MS = 600000, LINE = MCF_PATH + 128 };
static const int64_t LEAST_SIZE = (int64_t)4 << 30;

static int mb(int64_t bytes) { return (int)(bytes >> 20); }

/* Only one command at a time copies to or from folders, because two VMs may have the same one. */
static mcf_lock *wait_for_folders(mcf_vm_manager *m, mcf_progress *progress)
{
    char path[MCF_PATH];
    const int64_t deadline = mcf_clock_ms() + WAIT_MS;
    mcf_lock *lock = NULL;
    if (!mcf_path(path, "%s/usb.lock", m->home))
        return NULL;
    while (!(lock = mcf_lock_take(path)) && mcf_clock_ms() < deadline) {
        if (progress)
            progress->total = -1;
        if (!mcf_progress_add(progress, 0))
            break;
        mcf_sleep(200);
    }
    if (progress)
        progress->total = 0;
    if (!lock)
        mcf_vm_fail(m, "files of another USB drive are still being copied; try again later");
    return lock;
}

/* --- What was in the folder ----------------------------------------------- */

static int save_list(mcf_vm_manager *m, const char *path, const char *folder, const mcf_fat_list *list)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return mcf_vm_fail(m, "cannot write %s", path);
    fprintf(f, "version=1\nfolder=%s\n", folder);
    for (int i = 0; i < list->count; i++) {
        const mcf_fat_item *x = &list->items[i];
        if (!x->folder)
            for (int b = 0; b < 32; b++)
                fprintf(f, "%02x", x->hash[b]);
        fprintf(f, "%s %s\n", x->folder ? "folder" : "", x->path);
    }
    const int ok = !ferror(f);
    return (fclose(f) == 0 && ok) || mcf_vm_fail(m, "cannot write %s", path);
}

/* Without a list, reads only which folder it is. */
static int load_list(mcf_vm_manager *m, const char *name, char folder[MCF_PATH], mcf_fat_list *list)
{
    char path[MCF_PATH], line[LINE];
    folder[0] = '\0';
    if (!mcf_vm_file(m, path, name, "usb.conf"))
        return 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return mcf_vm_fail(m, "'%s' has no USB drive plugged in", name);
    int ok = fgets(line, sizeof line, f) && !strcmp(line, "version=1\n") && fgets(line, sizeof line, f) &&
             !strncmp(line, "folder=", 7);
    line[strcspn(line, "\n")] = '\0';
    ok = ok && mcf_path(folder, "%s", line + 7) && folder[0];
    while (ok && list && fgets(line, sizeof line, f)) {
        char *space = strchr(line, ' ');
        ok = space && strchr(space, '\n');
        if (!ok)
            break;
        *space = '\0';
        space[1 + strcspn(space + 1, "\n")] = '\0';
        mcf_fat_item *x = mcf_fat_add(list, -1, space + 1);
        ok = x != NULL;
        if (ok && !(x->folder = !strcmp(line, "folder"))) {
            ok = strlen(line) == 64;
            for (int b = 0; ok && b < 32; b++) {
                unsigned value;
                ok = sscanf(line + 2 * b, "%2x", &value) == 1;
                x->hash[b] = (uint8_t)value;
            }
        }
    }
    ok = ok && !ferror(f);
    fclose(f);
    return ok || mcf_vm_fail(m, "%s cannot be read", path);
}

int mcf_usb_folder(mcf_vm_manager *m, const char *name, char out[MCF_PATH])
{
    return mcf_vm_has_usb(m, name) && load_list(m, name, out, NULL);
}

void mcf_usb_free(mcf_usb_result *r) { mcf_fat_free(&r->gone); }

/* --- Plugging in ----------------------------------------------------------- */

typedef struct {
    const char *folder;
    mcf_fat_list *list;
    mcf_usb_result *result;
    mcf_progress *progress;
    int look; /* only for the size, so the files are not opened */
    int parent;
    const char *problem;
    int64_t total;
    int files;
} reading;

static void add_file(const char *name, void *context)
{
    reading *r = context;
    char path[MCF_PATH];
    int64_t size = 0;
    if (r->problem)
        return;
    if (!mcf_progress_add(r->progress, 0)) {
        r->problem = mcf_canceled;
        return;
    }
    if (r->list->count >= MCF_FAT_ITEMS) {
        r->problem = "it has too many files. Choose a folder with fewer";
        return;
    }
    const char *above = r->parent < 0 ? "" : r->list->items[r->parent].path;
    const int fits = mcf_path(path, "%s/%s%s%s", r->folder, above, *above ? "/" : "", name);
    const mcf_file_kind kind = fits ? mcf_file_about(path, &size) : MCF_OTHER_FILE;
    int ok = mcf_fat_valid_name(name) && (kind == MCF_FOLDER || (kind == MCF_FILE && size <= 0xffffffff));
    /* Linux allows two names that differ only in capital letters. */
    for (int i = r->list->count - 1; ok && i >= 0 && r->list->items[i].parent == r->parent; i--) {
        const char *other = strrchr(r->list->items[i].path, '/');
#ifndef _WIN32
        ok = mcf_fat_compare(other ? other + 1 : r->list->items[i].path, name) != 0;
#else
        (void)other;
        break;
#endif
    }
    if (ok && kind == MCF_FILE && !r->look) {
        FILE *f = fopen(path, "rb");
        ok = f != NULL;
        if (f)
            fclose(f);
    }
    if (!ok) {
        if (!r->result->skipped++)
            snprintf(r->result->first, MCF_PATH, "%s%s%s", above, *above ? "/" : "", name);
        return;
    }
    mcf_fat_item *x = mcf_fat_add(r->list, r->parent, name);
    if (!x) {
        r->problem = "there is not enough memory";
        return;
    }
    x->folder = kind == MCF_FOLDER;
    x->size = x->folder ? 0 : (uint32_t)size;
    x->time = mcf_file_time(path);
    r->files += !x->folder;
    r->total += x->size;
    if (r->total > (int64_t)MOST_GB << 30)
        r->problem = "it has more than 16 GB. Choose a smaller folder";
}

static int choose_folder(mcf_vm_manager *m, const char *folder, char out[MCF_PATH])
{
    int64_t size;
    if (!mcf_absolute_path(out, folder))
        return mcf_vm_fail(m, "the folder name is too long: %s", folder);
    size_t n = strlen(out), home = strlen(m->home);
    while (n > 1 && out[n - 1] == '/')
        out[--n] = '\0';
    if (n == 2 && out[1] == ':') /* a whole drive, where a slash must stay */
        return mcf_vm_fail(m, "%s/ is a whole drive. Choose a folder on it", out);
    if (strpbrk(out, "\r\n"))
        return mcf_vm_fail(m, "that folder has a name that cannot be used");
    if (mcf_file_about(out, &size) != MCF_FOLDER)
        return mcf_vm_fail(m, "%s is not a folder", out);
    if ((n >= home && mcf_same_path(out, m->home, home) && (!out[home] || out[home] == '/')) ||
        (n < home && mcf_same_path(out, m->home, n) && (m->home[n] == '/' || out[n - 1] == '/')))
        return mcf_vm_fail(m, "MCFabric keeps its virtual machines in %s, so choose a folder outside it", m->home);
    return 1;
}

/* Finds everything that is in the folder, and whether there is space for it. */
static int read_folders(mcf_vm_manager *m, reading *in)
{
    for (; !in->problem && in->parent < in->list->count; in->parent++) {
        char path[MCF_PATH];
        const mcf_fat_item *x = in->parent < 0 ? NULL : &in->list->items[in->parent];
        if (x && !x->folder)
            continue;
        if ((!mcf_path(path, "%s%s%s", in->folder, x ? "/" : "", x ? x->path : "") || !mcf_list_dir(path, add_file, in)) && !in->problem) {
            if (!x)
                in->problem = "it cannot be read";
            else if (!in->result->skipped++)
                snprintf(in->result->first, MCF_PATH, "%s", x->path);
        }
    }
    if (in->problem == mcf_canceled)
        return mcf_vm_fail(m, "%s", mcf_canceled);
    if (in->problem)
        return mcf_vm_fail(m, "%s cannot be a USB drive: %s", in->folder, in->problem);
    const int64_t space = mcf_free_disk(m->home), needed = mb(in->total) + SPARE_MB;
    return space < 0 || space >= needed ||
           mcf_vm_fail(m, "there is not enough space on the disk with the virtual machines: %lld MB are free, and %lld MB are needed",
                       (long long)space, (long long)needed);
}

int mcf_usb_measure(mcf_vm_manager *m, const char *folder, mcf_progress *progress, mcf_usb_size *size)
{
    mcf_fat_list list = {0};
    mcf_usb_result r = {0};
    reading in = {.folder = r.folder, .list = &list, .result = &r, .progress = progress, .look = 1, .parent = -1};
    const int ok = choose_folder(m, folder, r.folder) && read_folders(m, &in);
    size->files = in.files;
    size->bytes = in.total;
    mcf_fat_free(&list);
    return ok;
}

static int make_drive(mcf_vm_manager *m, const char *name, const char *folder, mcf_progress *progress, mcf_usb_result *r)
{
    char image[MCF_PATH], conf[MCF_PATH], new_image[MCF_PATH], new_conf[MCF_PATH];
    mcf_fat_list list = {0};
    reading in = {.folder = folder, .list = &list, .result = r, .progress = progress, .parent = -1};
    if (!mcf_vm_file(m, image, name, "usb.img") || !mcf_vm_file(m, new_image, name, "usb.img.new") ||
        !mcf_vm_file(m, conf, name, "usb.conf") || !mcf_vm_file(m, new_conf, name, "usb.conf.new"))
        return 0;
    int ok = read_folders(m, &in);
    int64_t size = 2 * in.total + ((int64_t)1 << 30);
    if (size < LEAST_SIZE)
        size = LEAST_SIZE;
    if (ok && progress)
        progress->total = in.total;
    if (ok) {
        const char *where = "", *problem = "the USB drive cannot be written";
        FILE *f = fopen(new_image, "wb");
        if (f) {
            problem = mcf_fat_write(f, size & ~(((int64_t)1 << 20) - 1), folder, &list, &where, progress);
            if (fclose(f) != 0 && !problem)
                problem = "the USB drive cannot be written";
        }
        if (!problem && !mcf_progress_add(progress, 0))
            problem = mcf_canceled;
        if (problem == mcf_canceled)
            ok = mcf_vm_fail(m, "%s", problem);
        else if (problem)
            ok = mcf_vm_fail(m, *where ? "%s: %s/%s" : "%s: %s%s", problem, folder, where);
    }
    ok = ok && save_list(m, new_conf, folder, &list);
    if (ok && (!mcf_remove_file(image) || !mcf_rename(new_image, image) || !mcf_rename(new_conf, conf)))
        ok = mcf_vm_fail(m, "cannot write %s", image);
    if (!ok) {
        mcf_remove_file(new_image);
        mcf_remove_file(new_conf);
    }
    mcf_fat_free(&list);
    return ok;
}

static int remove_drive(mcf_vm_manager *m, const char *name)
{
    char path[MCF_PATH];
    /* Without usb.conf there is no drive. */
    return (mcf_vm_file(m, path, name, "usb.conf") && mcf_remove_file(path) &&
            mcf_vm_file(m, path, name, "usb.img") && mcf_remove_file(path)) || mcf_vm_fail(m, "cannot delete %s", path);
}

/* --- The running VM --------------------------------------------------------- */

static int attach(mcf_vm_manager *m, const char *name)
{
    char reply[4096], ignored[4096];
    mcf_qmp *q = mcf_vm_connect(m, name);
    if (!q)
        return 0;
    int ok = mcf_qmp_command(q, "blockdev-add", "{\"driver\":\"raw\",\"node-name\":\"" MCF_USB_NODE "\",\"file\":"
                             "{\"driver\":\"file\",\"filename\":\"usb.img\"}}", reply, sizeof reply);
    if (ok) {
        ok = mcf_qmp_command(q, "device_add", "{\"driver\":\"usb-storage\",\"id\":\"" MCF_USB_DEVICE "\",\"drive\":\"" MCF_USB_NODE
                             "\",\"removable\":true}", reply, sizeof reply);
        if (!ok)
            mcf_qmp_command(q, "blockdev-del", "{\"node-name\":\"" MCF_USB_NODE "\"}", ignored, sizeof ignored);
    }
    mcf_qmp_close(q);
    return ok || mcf_vm_fail(m, "QEMU refused: %s", reply);
}

/* It may be gone already, if this was interrupted before. */
static int detach(mcf_vm_manager *m, const char *name)
{
    char reply[4096];
    mcf_qmp *q = mcf_vm_connect(m, name);
    if (!q)
        return 0;
    int ok = mcf_qmp_command(q, "device_del", "{\"id\":\"" MCF_USB_DEVICE "\"}", reply, sizeof reply) || strstr(reply, "DeviceNotFound");
    if (ok) {
        const int64_t deadline = mcf_clock_ms() + 10000;
        while (!(ok = mcf_qmp_command(q, "blockdev-del", "{\"node-name\":\"" MCF_USB_NODE "\"}", reply, sizeof reply) ||
                      strstr(reply, "Failed to find node")) && strstr(reply, "in use") && mcf_clock_ms() < deadline)
            mcf_sleep(100);
    }
    mcf_qmp_close(q);
    return ok || mcf_vm_fail(m, "QEMU refused: %s", reply);
}

int mcf_usb_plug(mcf_vm_manager *m, const char *name, const char *folder, mcf_progress *progress, mcf_usb_result *r)
{
    mcf_vm vm;
    char now[MCF_PATH];
    memset(r, 0, sizeof *r);
    if (!mcf_vm_load(m, name, &vm) || !choose_folder(m, folder, r->folder))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    if (!lock)
        return 0;
    int ok = 1;
    if (mcf_vm_has_usb(m, name)) {
        mcf_usb_folder(m, name, now);
        ok = mcf_vm_fail(m, "'%s' already has a USB drive plugged in, made from %s. Unplug it first", name, now);
    }
    const mcf_vm_state state = mcf_vm_get_state(m, name);
    if (ok && state == MCF_VM_NOT_RESPONDING)
        ok = mcf_vm_fail(m, "'%s' is running but QEMU is not responding", name);
    if (ok) {
        mcf_lock *folders = wait_for_folders(m, progress);
        ok = folders && make_drive(m, name, r->folder, progress, r);
        r->canceled = !ok && !mcf_progress_add(progress, 0);
        mcf_lock_release(folders);
    }
    if (ok && state != MCF_VM_STOPPED && !attach(m, name)) {
        ok = 0;
        mcf_vm_manager ignored = *m;
        if (mcf_vm_get_state(m, name) == MCF_VM_STOPPED)
            ok = 1; /* it was just turned off, and gets the drive when it starts */
        else
            remove_drive(&ignored, name);
    }
    mcf_lock_release(lock);
    return ok;
}

/* --- Unplugging -------------------------------------------------------------- */

static int by_path(const void *a, const void *b)
{
    return mcf_fat_compare(((const mcf_fat_item *)a)->path, ((const mcf_fat_item *)b)->path);
}

static int hash_file(const char *path, uint8_t hash[32])
{
    enum { BLOCK = 1 << 16 };
    mcf_sha256_state sum;
    size_t n;
    uint8_t *data = malloc(BLOCK);
    FILE *f = data ? fopen(path, "rb") : NULL;
    int ok = f != NULL;
    mcf_sha256_begin(&sum);
    while (ok && (n = fread(data, 1, BLOCK, f)) > 0)
        mcf_sha256_add(&sum, data, n);
    ok = ok && !ferror(f);
    if (f)
        fclose(f);
    free(data);
    mcf_sha256_end(&sum, hash);
    return ok;
}

static int same_file(const char *path, const uint8_t hash[32])
{
    uint8_t now[32];
    int64_t size;
    return mcf_file_about(path, &size) == MCF_FILE && hash_file(path, now) && !memcmp(now, hash, sizeof now);
}

/* A name that says where it comes from, such as "report (from web1).txt". */
static int other_name(char out[MCF_PATH], const char *path, const char *vm, int number)
{
    char again[16] = "";
    const char *name = strrchr(path, '/') + 1, *dot = strrchr(name, '.');
    if (!dot || dot == name)
        dot = name + strlen(name);
    if (number > 1)
        snprintf(again, sizeof again, " %d", number);
    return mcf_path(out, "%.*s (from %s%s)%s", (int)(dot - path), path, vm, again, dot);
}

typedef struct {
    mcf_vm_manager *m;
    const char *vm;
    mcf_fat fat;
    mcf_usb_result *result;
} syncing;

/* Writes a file beside its place first, so that no half of one is ever there. */
static int write_back(syncing *s, mcf_fat_item *x, const char *path, int replace, int *refused)
{
    char part[MCF_PATH], above[MCF_PATH];
    uint8_t hash[32];
    *refused = 0;
    mcf_path(above, "%s", path);
    *strrchr(above, '/') = '\0';
    if (!mcf_path(part, "%s/mcfabric-usb.part", above) || !mcf_make_dirs(above))
        return mcf_vm_fail(s->m, "cannot create the folder %s", above);
    memcpy(hash, x->hash, sizeof hash);
    FILE *f = fopen(part, "wb");
    if (!f)
        return mcf_vm_fail(s->m, "cannot write in the folder %s", above);
    if (s->fat.progress)
        s->fat.progress->total += x->size; /* it was read once already, to see if it changed */
    const char *problem = mcf_fat_copy(&s->fat, x, f);
    if (!problem && memcmp(hash, x->hash, sizeof hash) != 0)
        problem = "the USB drive cannot be read";
    if (fclose(f) != 0 && !problem)
        problem = "a file cannot be written. The disk may be full";
    if (!problem && !(replace ? mcf_replace_file(part, path) : mcf_rename(part, path)))
        *refused = 1; /* another program has it open, or it is read-only */
    if (problem || *refused)
        mcf_remove_file(part);
    else
        s->result->written++;
    return problem ? mcf_vm_fail(s->m, "%s: %s", problem, path) : !*refused;
}

/* Copies a file to the folder. 'before' is what it was when it was plugged in, or NULL. */
static int bring_back(syncing *s, mcf_fat_item *x, const mcf_fat_item *before, const char *path)
{
    char other[MCF_PATH];
    int64_t size;
    int refused = 0;
    const mcf_file_kind kind = mcf_file_about(path, &size);
    if (kind == MCF_FILE && same_file(path, x->hash))
        return 1;
    if (kind == MCF_NO_FILE || (kind == MCF_FILE && before && !s->result->careful && same_file(path, before->hash))) {
        if (write_back(s, x, path, kind == MCF_FILE, &refused))
            return 1;
        if (!refused)
            return 0;
    }
    for (int number = 1; number < 1000; number++) {
        if (!other_name(other, path, s->vm, number))
            break;
        if (same_file(other, x->hash))
            return 1; /* by an unplugging that did not finish */
        if (mcf_file_about(other, &size) != MCF_NO_FILE)
            continue;
        if (!write_back(s, x, other, 0, &refused))
            return refused ? mcf_vm_fail(s->m, "cannot write %s", other) : 0;
        s->result->renamed++;
        return 1;
    }
    return mcf_vm_fail(s->m, "cannot find a new name for %s", path);
}

static int synchronize(syncing *s, mcf_fat_list *before)
{
    mcf_fat_list now = {0};
    mcf_vm_manager *m = s->m;
    mcf_usb_result *r = s->result;
    int64_t size;
    const char *problem = mcf_fat_read(&s->fat, &now);
    char (*places)[MCF_PATH] = NULL; /* of folders */
    int *place = calloc((size_t)now.count + 1, sizeof *place), folders = 0;
    char *seen = calloc((size_t)before->count + 1, 1);
    for (int i = 0; !problem && i < now.count; i++)
        folders += now.items[i].folder;
    places = malloc((size_t)(folders + 1) * sizeof *places);
    if (!problem && (!places || !place || !seen))
        problem = "there is not enough memory";
    int ok = !problem || mcf_vm_fail(m, "%s", problem);
    for (int i = 0; ok && s->fat.progress && i < now.count; i++)
        s->fat.progress->total += now.items[i].size;
    if (ok)
        qsort(before->items, (size_t)before->count, sizeof *before->items, by_path);
    if (ok)
        mcf_path(places[0], "%s", r->folder);
    folders = 0;
    for (int i = 0; ok && i < now.count; i++) {
        mcf_fat_item *x = &now.items[i];
        char path[MCF_PATH];
        mcf_fat_item *was = before->count ? bsearch(x, before->items, (size_t)before->count, sizeof *x, by_path) : NULL;
        const char *full = was ? was->path : x->path, *slash = strrchr(full, '/');
        if (was)
            seen[was - before->items] = 1;
        if (!mcf_path(path, "%s/%s", places[x->parent < 0 ? 0 : place[x->parent]], slash ? slash + 1 : full)) {
            ok = mcf_vm_fail(m, "a file name is too long: %s", x->path);
        } else if (x->folder) {
            char *here = places[place[i] = ++folders];
            memcpy(here, path, sizeof path);
            /* Never through a link, which could lead anywhere. */
            for (int number = 1; ok && mcf_file_about(here, &size) != MCF_NO_FILE && mcf_file_about(here, &size) != MCF_FOLDER; number++)
                ok = other_name(here, path, s->vm, number) || mcf_vm_fail(m, "a file name is too long: %s", path);
            if (ok && !(was && was->folder) && !mcf_make_dirs(here))
                ok = mcf_vm_fail(m, "cannot create %s", here);
        } else {
            problem = mcf_fat_copy(&s->fat, x, NULL);
            if (problem)
                ok = mcf_vm_fail(m, "%s: %s", problem, x->path);
            else if (!was || was->folder || memcmp(was->hash, x->hash, sizeof x->hash) != 0)
                ok = bring_back(s, x, was && !was->folder ? was : NULL, path);
        }
    }
    /* A file may only seem to be missing if the VM was still writing. */
    for (int i = 0; ok && !r->careful && i < before->count; i++) {
        const mcf_fat_item *x = &before->items[i];
        char path[MCF_PATH];
        if (seen[i] || !mcf_path(path, "%s/%s", r->folder, x->path) ||
            !(x->folder ? mcf_file_about(path, &size) == MCF_FOLDER : same_file(path, x->hash)))
            continue;
        mcf_fat_item *gone = mcf_fat_add(&r->gone, -1, x->path);
        if (!gone)
            ok = mcf_vm_fail(m, "there is not enough memory");
        else {
            gone->folder = x->folder;
            memcpy(gone->hash, x->hash, sizeof gone->hash);
        }
    }
    free(places);
    free(place);
    free(seen);
    mcf_fat_free(&now);
    return ok;
}

/* Whether a system has the drive mounted, as far as the drive says. */
static int in_use(const char *image)
{
    mcf_fat fat;
    FILE *f = fopen(image, "rb");
    const int used = f && !mcf_fat_open(&fat, f) && (mcf_fat_close(&fat), fat.in_use);
    if (f)
        fclose(f);
    return used;
}

int mcf_usb_unplug(mcf_vm_manager *m, const char *name, mcf_usb_way way, mcf_progress *progress, mcf_usb_result *r)
{
    char image[MCF_PATH];
    mcf_fat_list before = {0};
    mcf_vm_manager result = {0};
    int64_t size;
    memset(r, 0, sizeof *r);
    mcf_lock *lock = mcf_vm_lock(m, name);
    if (!lock)
        return 0;
    int ok = mcf_vm_file(m, image, name, "usb.img");
    if (ok && !mcf_vm_has_usb(m, name))
        ok = mcf_vm_fail(m, "'%s' has no USB drive plugged in", name);
    ok = ok && (load_list(m, name, r->folder, way == MCF_USB_DISCARD ? NULL : &before) || way == MCF_USB_DISCARD);
    if (ok && way != MCF_USB_DISCARD && mcf_file_about(r->folder, &size) != MCF_FOLDER)
        ok = mcf_vm_fail(m, "the folder %s was not found, so the files of the USB drive cannot be copied back. Put the folder "
                            "back, or make an empty one with that name", r->folder);
    if (ok && mcf_vm_get_state(m, name) != MCF_VM_STOPPED) {
        if (way == MCF_USB_NORMAL && in_use(image)) {
            r->in_use = 1;
            ok = mcf_vm_fail(m, "'%s' is still using its USB drive. Unmount or eject it there first, or some files may not be complete", name);
        }
        ok = ok && (detach(m, name) || mcf_vm_get_state(m, name) == MCF_VM_STOPPED);
    }
    if (ok && way != MCF_USB_DISCARD) {
        syncing s = {&result, name, {0}, r};
        FILE *f = fopen(image, "rb");
        const char *problem = f ? mcf_fat_open(&s.fat, f) : "the USB drive is missing";
        mcf_lock *folders = problem ? NULL : wait_for_folders(m, progress);
        if (problem)
            mcf_vm_fail(&result, "%s", problem);
        r->careful = s.fat.in_use;
        s.fat.progress = progress;
        ok = !problem && folders && synchronize(&s, &before);
        mcf_lock_release(folders);
        mcf_fat_close(&s.fat);
        if (f)
            fclose(f);
        if (!ok && result.message[0])
            mcf_vm_fail(m, "The files could not all be copied back: %s\n\nThe USB drive is kept, so nothing is lost. You can unplug it "
                           "again to go on, or start '%s' again to use the drive there", result.message, name);
    }
    ok = ok && remove_drive(m, name);
    mcf_fat_free(&before);
    mcf_lock_release(lock);
    return ok;
}

int mcf_usb_delete_gone(const mcf_usb_result *r)
{
    int count = 0;
    char path[MCF_PATH];
    int64_t size;
    /* Sorted by path, so what is in a folder comes after it. */
    for (int i = r->gone.count - 1; i >= 0; i--) {
        const mcf_fat_item *x = &r->gone.items[i];
        if (!mcf_path(path, "%s/%s", r->folder, x->path))
            continue;
        if (x->folder ? mcf_file_about(path, &size) == MCF_FOLDER && mcf_remove_dir(path) : same_file(path, x->hash) && mcf_remove_file(path))
            count++;
    }
    return count;
}
