/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Moves VMs, images and networks to another folder, and checks that nothing is lost if that fails. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "core/lab.h"
#include "core/move.h"
#include "platform/net.h"

enum { BIG = 5 * 1024 * 1024 + 123 };
#ifdef _WIN32
#define PLACE "test-move"
#else
#define PLACE "/tmp/mcf-test-move"
#endif
#define FROM PLACE "/old"
#define TO PLACE "/deeper/new"
static mcf_vm_manager m;
static const char *const files[] = {"images/base.qcow2", "vms/one/vm.conf", "vms/one/disk.qcow2", "vms/one/seed/user-data",
                                    "vms/two/vm.conf", "vms/two/my notes.txt", "networks/lab/active.topology"};
enum { FILES = sizeof files / sizeof *files };

static void write_file(const char *home, const char *name, size_t size)
{
    char path[MCF_PATH];
    CHECK(mcf_path(path, "%s/%s", home, name));
    char *slash = strrchr(path, '/');
    *slash = '\0';
    CHECK(mcf_make_dirs(path));
    *slash = '/';
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    uint32_t x = (uint32_t)size;
    for (size_t i = 0; f && i < size; i++) {
        x = x * 1664525u + 1013904223u;
        fputc((int)(x >> 24), f);
    }
    CHECK(f && fclose(f) == 0);
}

static int right_file(const char *home, const char *name, size_t size)
{
    char path[MCF_PATH];
    uint32_t x = (uint32_t)size;
    size_t n = 0;
    int c;
    FILE *f = mcf_path(path, "%s/%s", home, name) ? fopen(path, "rb") : NULL;
    int ok = f != NULL;
    for (; ok && (c = fgetc(f)) != EOF; n++) {
        x = x * 1664525u + 1013904223u;
        ok = c == (int)(x >> 24);
    }
    if (f)
        fclose(f);
    return ok && n == size;
}

static size_t size_of(int i) { return i == 0 ? BIG : i == 2 ? BIG / 2 : (size_t)(i * 100 + 1); }

static int all_in(const char *home)
{
    int found = 0;
    for (int i = 0; i + 1 < FILES; i++) /* the last one is a real topology */
        found += right_file(home, files[i], size_of(i));
    return found;
}

static int in_the_way(const char *folder)
{
    char path[MCF_PATH];
    int64_t size;
    return mcf_path(path, "%s", folder) && mcf_file_about(path, &size) != MCF_NO_FILE;
}

typedef struct { int64_t stop_at, last, total; int uses, refuse; } story;
static int watch(void *context, int64_t done, int64_t total)
{
    story *s = context;
    CHECK(done > s->last && done <= total);
    s->last = done;
    s->total = total;
    return !s->stop_at || done < s->stop_at;
}
static int use(void *context, const char *folder)
{
    story *s = context;
    s->uses++;
    CHECK(all_in(folder) == FILES - 1 && all_in(m.home) == FILES - 1); /* the old files are still there */
    return !s->refuse;
}

static int move(const char *to, story *s, const char *why)
{
    mcf_move_steps steps = {watch, use, s};
    int ok = mcf_move_home(&m, to, &steps);
    if (ok ? why != NULL : !why || !strstr(m.message, why))
        printf("moving to %s: %s\n", to, ok ? "it worked" : m.message);
    return ok == !why && (ok || strstr(m.message, why));
}

static void remove_tree(const char *name, void *context)
{
    char path[MCF_PATH];
    int64_t size;
    if (!mcf_path(path, "%s/%s", (const char *)context, name))
        return;
    if (mcf_file_about(path, &size) == MCF_FOLDER) {
        mcf_list_dir(path, remove_tree, path);
        mcf_remove_dir(path);
    } else {
        mcf_make_writable(path);
        mcf_remove_file(path);
    }
}

int main(void)
{
    char path[MCF_PATH], id[] = "lab", place[] = PLACE;
    int count;
    CHECK(mcf_net_start());
    mcf_list_dir(PLACE, remove_tree, place);
    CHECK(mcf_vm_manager_open(&m, FROM));
    for (int i = 0; i + 1 < FILES; i++)
        write_file(FROM, files[i], size_of(i));
    write_file(FROM, "my own.txt", 10);
    CHECK(mcf_make_read_only(FROM "/images/base.qcow2"));
    CHECK(mcf_lab_save(&m, id, "[global]\nversion=1\nname=Lab\n[switches]\ns1|S\n-iface|intX\n[hosts]\na|A\n-iface|int1\n"
                               "[links]\na.int1|s1.intX\n"));
    int64_t size = mcf_move_size(&m, &count);
    CHECK(count == FILES && size > BIG + BIG / 2 && size < BIG + BIG / 2 + 5000);

    /* What is refused changes nothing. */
    story s = {0};
    CHECK(move(FROM, &s, "already"));
    CHECK(move(FROM "/", &s, "already"));
    CHECK(move(FROM "/vms/new", &s, "inside"));
    write_file(PLACE "/used", "vms/other/vm.conf", 5);
    CHECK(move(PLACE "/used", &s, "already"));
    CHECK(right_file(PLACE "/used", "vms/other/vm.conf", 5));
    write_file(PLACE, "file", 5);
    CHECK(move(PLACE "/file/new", &s, "cannot create"));
    CHECK(mcf_lab_run(&m, id) && move(TO, &s, "stop it first") && mcf_lab_stop(&m, id));
    CHECK(mcf_path(path, "%s/vms/two.lock", m.home));
    mcf_lock *lock = mcf_lock_take(path);
    CHECK(lock && move(TO, &s, "another command"));
    mcf_lock_release(lock);
    CHECK(!s.last && !s.uses && !in_the_way(TO) && all_in(FROM) == FILES - 1);

    /* Neither does canceling, while copying or checking, or if the new folder cannot be remembered. */
    for (int part = 1; part < 10; part++) {
        s = (story){.stop_at = 2 * size * part / 10};
        CHECK(move(TO, &s, "canceled") && !s.uses && !in_the_way(TO) && all_in(FROM) == FILES - 1);
    }
    s = (story){.refuse = 1};
    CHECK(move(TO, &s, "remembered") && s.uses == 1 && !in_the_way(TO) && all_in(FROM) == FILES - 1);

    /* A folder that exists already stays, with what is in it. */
    write_file(TO, "holiday.jpg", 5);
    s = (story){.stop_at = size};
    CHECK(move(TO, &s, "canceled") && right_file(TO, "holiday.jpg", 5) && !in_the_way(TO "/vms"));

    s = (story){0};
    CHECK(move(TO, &s, NULL) && s.uses == 1 && !m.message[0]);
    CHECK(s.last == s.total && s.total == 2 * size && strstr(m.home, "/deeper/new"));
    CHECK(all_in(TO) == FILES - 1 && mcf_is_read_only(TO "/images/base.qcow2") && !mcf_is_read_only(TO "/vms/one/disk.qcow2"));
    CHECK(right_file(FROM, "my own.txt", 10) && !in_the_way(FROM "/vms") && !in_the_way(FROM "/images") && !in_the_way(FROM "/networks"));
    CHECK(mcf_lab_run(&m, id) && mcf_lab_stop(&m, id));

    /* And back, into the folder that was left. */
    s = (story){0};
    CHECK(move(FROM, &s, NULL) && all_in(FROM) == FILES - 1 && right_file(TO, "holiday.jpg", 5));

    mcf_list_dir(PLACE, remove_tree, place);
    CHECK(mcf_remove_dir(PLACE));
    mcf_net_stop();
    FINISH();
}
