/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Makes USB drives from folders, and copies changes back. What a VM would change on a drive is
 * done here by making the drive again from another folder. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "common/sha256.h"
#include "virtualization/usb.h"

#ifdef _WIN32
#define PLACE "test-usb-files"
#else
#define PLACE "/tmp/mcf-test-usb"
#endif
#define HOST PLACE "/my files, \xc3\xa9" /* what is shared */
#define GUEST PLACE "/guest"            /* what a VM has on its drive */
static mcf_vm_manager m;
static mcf_usb_result r;

static void put(const char *folder, const char *name, const char *text)
{
    char path[MCF_PATH];
    CHECK(mcf_path(path, "%s/%s", folder, name));
    char *slash = strrchr(path, '/');
    *slash = '\0';
    CHECK(mcf_make_dirs(path));
    *slash = '/';
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static int is(const char *folder, const char *name, const char *text)
{
    char path[MCF_PATH], got[256] = "";
    mcf_path(path, "%s/%s", folder, name);
    if (!text)
        return !mcf_exists(path);
    mcf_read_text(path, got, sizeof got);
    return mcf_exists(path) && !strcmp(got, text);
}

static void delete(const char *folder, const char *name)
{
    char path[MCF_PATH];
    mcf_path(path, "%s/%s", folder, name);
    CHECK(mcf_exists(path) && mcf_remove_file(path));
}

typedef struct { char *names[1000]; int count; } names;
static void keep(const char *name, void *context)
{
    names *n = context;
    char *copy = malloc(strlen(name) + 1);
    if (copy && n->count < 1000)
        n->names[n->count++] = strcpy(copy, name);
}

static void delete_all(const char *path)
{
    names inside = {{0}, 0};
    int64_t size;
    if (mcf_file_about(path, &size) != MCF_FOLDER) {
        mcf_make_writable(path);
        mcf_remove_file(path);
        return;
    }
    mcf_list_dir(path, keep, &inside);
    for (int i = 0; i < inside.count; i++) {
        char deeper[MCF_PATH];
        if (mcf_path(deeper, "%s/%s", path, inside.names[i]))
            delete_all(deeper);
        free(inside.names[i]);
    }
    CHECK(mcf_remove_dir(path));
}

static int reading_from; /* the item whose folder is being listed */
static const char *top;
static void collect(const char *name, void *context)
{
    mcf_fat_list *list = context;
    char path[MCF_PATH];
    int64_t size = 0;
    mcf_fat_item *x = mcf_fat_add(list, reading_from, name);
    CHECK(x && mcf_path(path, "%s/%s", top, x->path));
    x->folder = mcf_file_about(path, &size) == MCF_FOLDER;
    x->size = x->folder ? 0 : (uint32_t)size;
    x->time = mcf_file_time(path);
}

/* Changes what is on the drive of a VM, optionally as one that is still mounted. */
static void write_drive(const char *vm, const char *folder, int mounted)
{
    char path[MCF_PATH];
    const char *where;
    mcf_fat_list list = {0};
    top = folder;
    for (reading_from = -1; reading_from < list.count; reading_from++)
        if (reading_from < 0 || list.items[reading_from].folder) {
            mcf_path(path, "%s%s%s", folder, reading_from < 0 ? "" : "/", reading_from < 0 ? "" : list.items[reading_from].path);
            CHECK(mcf_list_dir(path, collect, &list));
        }
    CHECK(mcf_vm_file(&m, path, vm, "usb.img"));
    FILE *f = fopen(path, "wb");
    CHECK(f && !mcf_fat_write(f, (int64_t)1 << 30, folder, &list, &where, NULL));
    if (mounted)
        CHECK(mcf_seek(f, 2048 * 512 + 65) && fputc(1, f) == 1);
    CHECK(fclose(f) == 0);
    mcf_fat_free(&list);
}

static void add_vm(const char *name)
{
    char file[MCF_PATH], text[512];
    snprintf(text, sizeof text, "[vm]\nversion=1\nname=%s\nmemory=1024\ncpus=1\nmac=52:54:00:00:00:01\nnet=none\naccel=tcg\nbase=\niso=\n", name);
    mcf_path(file, "vms/%s/vm.conf", name);
    put(m.home, file, text);
}

static int plug(const char *vm)
{
    mcf_usb_free(&r);
    return mcf_usb_plug(&m, vm, HOST, NULL, &r);
}

static int unplug(const char *vm, mcf_usb_way way)
{
    mcf_usb_free(&r);
    const int ok = mcf_usb_unplug(&m, vm, way, NULL, &r);
    if (!ok)
        printf("  (says: %s)\n", m.message);
    return ok;
}

static int gone(const char *path)
{
    for (int i = 0; i < r.gone.count; i++)
        if (!strcmp(r.gone.items[i].path, path))
            return 1;
    return 0;
}

static void hashes(void)
{
    static const char *const known[] = {"e3b0c442", "ba7816bf", "248d6a61"};
    static const char *const text[] = {"", "abc", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"};
    uint8_t whole[32], parts[32], data[300];
    char hex[9];
    for (int i = 0; i < 3; i++) {
        mcf_sha256(text[i], strlen(text[i]), whole);
        snprintf(hex, sizeof hex, "%02x%02x%02x%02x", whole[0], whole[1], whole[2], whole[3]);
        CHECK(!strcmp(hex, known[i]));
    }
    for (size_t i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 7);
    for (size_t n = 0; n < sizeof data; n++) {
        mcf_sha256_state s;
        mcf_sha256(data, n, whole);
        mcf_sha256_begin(&s);
        for (size_t at = 0, step = 1; at < n; at += step, step = step * 3 % 71 + 1)
            mcf_sha256_add(&s, data + at, at + step > n ? n - at : step);
        mcf_sha256_end(&s, parts);
        CHECK(!memcmp(whole, parts, sizeof whole));
    }
}

static void valid_names(void)
{
    static const char *const good[] = {"a", "report.txt", ".bashrc", "\xe2\x82\xac.txt", "\xf0\x9f\x98\x80", "console", "com10", "a b"};
    static const char *const bad[] = {"", ".", "..", "a/b", "a\\b", "c:x", "a.", "a ", " a", "nul", "CON.txt", "com1", "a\nb", "a\x7f",
                                      "\xff", "\xc0\xaf", "\xed\xa0\x80", "what?"};
    for (size_t i = 0; i < sizeof good / sizeof *good; i++)
        CHECK(mcf_fat_valid_name(good[i]));
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(!mcf_fat_valid_name(bad[i]));
}

/* Changes in the VM, in the folder, in both, and in none. */
static void changes(void)
{
    static const char *const same[] = {"same.txt", "changed.txt", "both.txt", "here only.txt", "gone.txt", "gone but changed.txt",
                                       "deleted here.txt", "deleted here, changed.txt", "deep/er/file.txt", "old/one.txt", "locked.txt"};
    char name[301], file[MCF_PATH];
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) {
        put(HOST, same[i], "before");
        put(GUEST, same[i], "before");
    }
    memset(name, 'x', sizeof name);
    name[120] = '\0';
    put(HOST, name, "long name"); put(GUEST, name, "long name");
    put(HOST, "empty", ""); put(GUEST, "empty", "");
    CHECK(plug("one") && r.skipped == 0);
    CHECK(!plug("one") && strstr(m.message, "already has"));
    CHECK(mcf_usb_folder(&m, "one", file) && strstr(file, "my files") && !mcf_vm_delete(&m, "one") && strstr(m.message, "Unplug it first"));

    put(GUEST, "changed.txt", "in the VM");
    put(GUEST, "both.txt", "in the VM");
    put(GUEST, "SAME.TXT", "before"); /* on Linux this is another file here */
    put(GUEST, "deleted here, changed.txt", "in the VM");
    put(GUEST, "new/folder/\xc3\xa9t\xc3\xa9 \xf0\x9f\x98\x80.txt", "new");
    put(GUEST, "new in both.txt", "in the VM");
    put(GUEST, "new and same.txt", "same");
    put(GUEST, "empty", "not any more");
    put(GUEST, "locked.txt", "in the VM");
    delete(GUEST, "gone.txt");
    delete(GUEST, "gone but changed.txt");
    delete(GUEST, "old/one.txt");
    delete_all(GUEST "/old");
    put(HOST, "both.txt", "here");
    put(HOST, "here only.txt", "here");
    put(HOST, "gone but changed.txt", "here");
    put(HOST, "new in both.txt", "here");
    put(HOST, "new and same.txt", "same");
    delete(HOST, "deleted here.txt");
    delete(HOST, "deleted here, changed.txt");
#ifdef _WIN32
    CHECK(mcf_make_read_only(HOST "/locked.txt"));
#endif
    write_drive("one", GUEST, 0);
    CHECK(unplug("one", MCF_USB_NORMAL) && !r.careful && !r.in_use);
    CHECK(is(HOST, "same.txt", "before") && is(HOST, "changed.txt", "in the VM") && is(HOST, "here only.txt", "here"));
    CHECK(is(HOST, "both.txt", "here") && is(HOST, "both (from one).txt", "in the VM"));
    CHECK(is(HOST, "new in both.txt", "here") && is(HOST, "new in both (from one).txt", "in the VM"));
    CHECK(is(HOST, "new and same.txt", "same") && is(HOST, "new and same (from one).txt", NULL));
    CHECK(is(HOST, "deleted here.txt", NULL) && is(HOST, "deleted here, changed.txt", "in the VM"));
    CHECK(is(HOST, "new/folder/\xc3\xa9t\xc3\xa9 \xf0\x9f\x98\x80.txt", "new") && is(HOST, "empty", "not any more"));
    CHECK(is(HOST, name, "long name") && is(HOST, "mcfabric-usb.part", NULL));
#ifdef _WIN32
    CHECK(is(HOST, "locked.txt", "before") && is(HOST, "locked (from one).txt", "in the VM") && r.renamed == 3);
#else
    CHECK(is(HOST, "locked.txt", "in the VM") && r.renamed == 2);
#endif
    CHECK(gone("gone.txt") && gone("old") && gone("old/one.txt") && !gone("gone but changed.txt") && !gone("deleted here.txt") && r.gone.count == 3);
    put(HOST, "old/mine.txt", "here"); /* since then */
    CHECK(mcf_usb_delete_gone(&r) == 2);
    CHECK(is(HOST, "gone.txt", NULL) && is(HOST, "old/one.txt", NULL) && is(HOST, "old/mine.txt", "here") && is(HOST, "gone but changed.txt", "here"));
    CHECK(!mcf_vm_has_usb(&m, "one") && !unplug("one", MCF_USB_NORMAL) && strstr(m.message, "no USB drive"));
    mcf_make_writable(HOST "/locked.txt");
    delete_all(HOST);
    delete_all(GUEST);
}

/* Two VMs have the same folder, and both change things. */
static void two_vms(void)
{
    put(HOST, "shared.txt", "before"); put(HOST, "a.txt", "before"); put(HOST, "b.txt", "before");
    CHECK(plug("one") && plug("two"));
    put(PLACE "/g1", "shared.txt", "one"); put(PLACE "/g1", "a.txt", "one"); put(PLACE "/g1", "b.txt", "before"); put(PLACE "/g1", "new1", "one");
    put(PLACE "/g2", "shared.txt", "two"); put(PLACE "/g2", "a.txt", "before"); put(PLACE "/g2", "b.txt", "two"); put(PLACE "/g2", "new2", "two");
    write_drive("one", PLACE "/g1", 0);
    write_drive("two", PLACE "/g2", 0);
    CHECK(unplug("one", MCF_USB_NORMAL) && r.written == 3 && !r.renamed);
    CHECK(unplug("two", MCF_USB_NORMAL) && r.written == 3 && r.renamed == 1);
    CHECK(is(HOST, "shared.txt", "one") && is(HOST, "shared (from two).txt", "two"));
    CHECK(is(HOST, "a.txt", "one") && is(HOST, "b.txt", "two") && is(HOST, "new1", "one") && is(HOST, "new2", "two"));
    CHECK(r.gone.count == 0);
    delete_all(PLACE "/g1");
    delete_all(PLACE "/g2");
    delete_all(HOST);
}

static void trouble(void)
{
    char path[MCF_PATH];
    /* Not unmounted: nothing in the folder is replaced, or seems to be deleted. */
    put(HOST, "a.txt", "before"); put(HOST, "b.txt", "before");
    CHECK(plug("one"));
    put(GUEST, "a.txt", "half");
    write_drive("one", GUEST, 1);
    CHECK(unplug("one", MCF_USB_NORMAL) && r.careful && !r.gone.count && is(HOST, "a.txt", "before") && is(HOST, "a (from one).txt", "half"));

    /* The folder is away, so the drive is kept. Repeating it does not make more copies. */
    CHECK(plug("one"));
    write_drive("one", GUEST, 1);
    CHECK(mcf_replace_file(HOST, PLACE "/away") && !unplug("one", MCF_USB_NORMAL) && strstr(m.message, "was not found") && mcf_vm_has_usb(&m, "one"));
    CHECK(mcf_replace_file(PLACE "/away", HOST) && unplug("one", MCF_USB_NORMAL) && r.written == 0);
    CHECK(is(HOST, "a (from one 2).txt", NULL));

    CHECK(plug("one") && unplug("one", MCF_USB_DISCARD) && !mcf_vm_has_usb(&m, "one"));
    CHECK(mcf_vm_file(&m, path, "one", "usb.img") && !mcf_exists(path));

    /* Folders that cannot be used. */
    CHECK(!mcf_usb_plug(&m, "one", m.home, NULL, &r) && !mcf_usb_plug(&m, "one", PLACE, NULL, &r) && strstr(m.message, "outside"));
    CHECK(mcf_path(path, "%s/vms", m.home) && !mcf_usb_plug(&m, "one", path, NULL, &r) && !mcf_usb_plug(&m, "one", HOST "/a.txt", NULL, &r));
    CHECK(!mcf_usb_plug(&m, "one", PLACE "/nothing", NULL, &r) && !mcf_usb_plug(&m, "nobody", HOST, NULL, &r) && !mcf_vm_has_usb(&m, "one"));
#ifndef _WIN32
    put(HOST, "what?.txt", "x"); put(HOST, "A.TXT", "x");
    CHECK(plug("one") && r.skipped == 2 && unplug("one", MCF_USB_NORMAL) && is(HOST, "what?.txt", "x"));
#endif

    /* A drive with something else on it, and drives that a bad program in the VM made. */
    CHECK(plug("one") && mcf_vm_file(&m, path, "one", "usb.img"));
    FILE *f = fopen(path, "r+b");
    char zeros[4096] = {0};
    CHECK(f && mcf_seek(f, 2048 * 512) && fwrite(zeros, 1, sizeof zeros, f) == sizeof zeros && fclose(f) == 0);
    CHECK(!unplug("one", MCF_USB_NORMAL) && strstr(m.message, "formatted") && mcf_vm_has_usb(&m, "one"));
    write_drive("one", GUEST, 0);
    CHECK(unplug("one", MCF_USB_NORMAL));
    delete_all(GUEST);
    delete_all(HOST);

    put(HOST, "folder/inside.txt", "x"); put(HOST, "evil.txt", "x");
    CHECK(mcf_make_dirs(HOST "/z"));
    uint32_t x = 12345;
    for (int round = 0; round < 60; round++) { /* must end, and stay inside the folder */
        CHECK(plug("one"));
        f = fopen(path, "r+b");
        CHECK(f != NULL);
        const int64_t base = 2048 * 512, table = 8192 * 1024; /* the tables of a drive of 4 GB */
        for (int i = 0; f && i < 12; i++) {
            x = x * 1664525u + 1013904223u;
            const int64_t place = round % 3 == 0 ? base + 32 * 512 + (x >> 16) % 48 : round % 3 == 1 ? base + 11 + (x >> 16) % 40 :
                                                   base + 32 * 512 + table + (x >> 16) % 4096;
            CHECK(mcf_seek(f, place) && fputc((int)(x >> 8 & 0xff), f) >= 0);
        }
        CHECK(f && fclose(f) == 0);
        mcf_usb_free(&r);
        if (!mcf_usb_unplug(&m, "one", MCF_USB_NORMAL, NULL, &r))
            CHECK(mcf_usb_unplug(&m, "one", MCF_USB_DISCARD, NULL, &r));
        CHECK(is(HOST, "evil.txt", "x") && is(HOST, "folder/inside.txt", "x"));
    }
    delete_all(HOST);

    /* A name that would lead outside the folder. Its checksum is of the short name, so stays right. */
    put(HOST, "aaXevilX.txt", "bad"); /* a name of 12 characters has one long entry */
    CHECK(plug("one") && (f = fopen(path, "r+b")) != NULL);
    int changed = 0;
    for (int64_t at = 0; f && at < 32 << 20 && !changed; at += 512) {
        uint8_t data[512];
        if (mcf_seek(f, at) && fread(data, 1, sizeof data, f) == sizeof data && data[33] == 'a' && data[35] == 'a' && data[37] == 'X') {
            data[33] = data[35] = '.';
            data[37] = '/';
            CHECK(mcf_seek(f, at) && fwrite(data, 1, sizeof data, f) == sizeof data);
            changed = 1;
        }
    }
    CHECK(changed && f && fclose(f) == 0);
    CHECK(unplug("one", MCF_USB_NORMAL) && is(HOST, ".._evilX.txt", "bad") && is(PLACE, "evilX.txt", NULL));
    delete_all(HOST);
}

/* Bigger files, many of them, and folders that need more than one cluster. */
static void many(void)
{
    enum { BIG = 9 * 1024 * 1024 + 77, COUNT = 600 };
    char name[64], text[32];
    uint8_t one[32], two[32];
    int64_t size;
    for (int i = 0; i < COUNT; i++) {
        snprintf(name, sizeof name, "many/a file with number %d.txt", i);
        snprintf(text, sizeof text, "%d", i);
        put(GUEST, name, text);
    }
    char *big = malloc(BIG);
    uint32_t x = 1;
    for (int i = 0; big && i < BIG; i++)
        big[i] = (char)((x = x * 1664525u + 1013904223u) >> 24);
    FILE *f = fopen(GUEST "/big.bin", "wb");
    CHECK(big && f && fwrite(big, 1, BIG, f) == BIG && fclose(f) == 0);
    mcf_sha256_state s;
    mcf_sha256_begin(&s);
    mcf_sha256_add(&s, big, BIG);
    mcf_sha256_end(&s, one);
    put(HOST, "x", "x");
    CHECK(plug("one"));
    write_drive("one", GUEST, 0);
    CHECK(unplug("one", MCF_USB_NORMAL) && r.written == COUNT + 1 && mcf_file_about(HOST "/big.bin", &size) == MCF_FILE && size == BIG);
    f = fopen(HOST "/big.bin", "rb");
    CHECK(f && fread(big, 1, BIG, f) == BIG && fclose(f) == 0);
    mcf_sha256_begin(&s);
    mcf_sha256_add(&s, big, BIG);
    mcf_sha256_end(&s, two);
    free(big);
    CHECK(!memcmp(one, two, sizeof one) && is(HOST, "many/a file with number 0.txt", "0") && is(HOST, "many/a file with number 599.txt", "599"));
}

/* How far it is, and stopping it. */
static int64_t stop_at, last_done, last_total;
static int calls, backwards;
static int step(void *context, int64_t done, int64_t total)
{
    (void)context;
    backwards += done < last_done || done > total;
    last_done = done;
    last_total = total;
    calls++;
    return stop_at < 0 || (total ? done < stop_at : stop_at > 0);
}

static int plug_until(int64_t stop)
{
    mcf_progress p = {.step = step};
    stop_at = stop;
    last_done = last_total = 0;
    calls = backwards = 0;
    mcf_usb_free(&r);
    return mcf_usb_plug(&m, "one", HOST, &p, &r);
}

static void progress(void)
{
    enum { BIG = 3 * 1024 * 1024 + 5 };
    char image[MCF_PATH], new_image[MCF_PATH], new_conf[MCF_PATH];
    mcf_usb_size size;
    mcf_progress p = {.step = step};
    char *big = calloc(1, BIG);
    delete_all(HOST);
    CHECK(big && mcf_make_dirs(HOST "/folder"));
    FILE *f = fopen(HOST "/folder/big.bin", "wb");
    CHECK(f && fwrite(big, 1, BIG, f) == BIG && fclose(f) == 0);
    free(big);
    put(HOST, "a.txt", "before");

    stop_at = -1;
    CHECK(mcf_usb_measure(&m, HOST, &p, &size) && size.files == 2 && size.bytes == BIG + 6);
    CHECK(mcf_usb_measure(&m, HOST, NULL, &size) && size.files == 2);
    stop_at = 0;
    CHECK(!mcf_usb_measure(&m, HOST, &p, &size) && strstr(m.message, "canceled"));
    CHECK(!mcf_usb_measure(&m, m.home, NULL, &size) && strstr(m.message, "outside"));

    CHECK(mcf_vm_file(&m, image, "one", "usb.img") && mcf_vm_file(&m, new_image, "one", "usb.img.new") && mcf_vm_file(&m, new_conf, "one", "usb.conf.new"));
    /* While it looks at the files, in the middle of one, and after the last one. */
    const int64_t stops[] = {0, 1 << 20, BIG + 6};
    for (int i = 0; i < 3; i++) {
        CHECK(!plug_until(stops[i]) && r.canceled && strstr(m.message, "canceled") && last_done >= (i ? stops[i] : 0) && last_done < stops[i] + (1 << 19));
        CHECK(!mcf_vm_has_usb(&m, "one") && !mcf_exists(image) && !mcf_exists(new_image) && !mcf_exists(new_conf));
    }
    CHECK(plug_until(-1) && !r.canceled && !backwards && calls > 10 && last_done == BIG + 6 && last_total == BIG + 6);

    /* Unplugging goes on to the end, whatever it is told. */
    put(GUEST, "new.txt", "123");
    write_drive("one", GUEST, 0);
    stop_at = 0;
    last_done = last_total = 0;
    p.done = p.total = 0;
    mcf_usb_free(&r);
    CHECK(mcf_usb_unplug(&m, "one", MCF_USB_NORMAL, &p, &r) && last_done == last_total && last_done >= 6 && is(HOST, "new.txt", "123"));
}

int main(void)
{
    if (mcf_exists(PLACE))
        delete_all(PLACE);
    CHECK(mcf_make_dirs(PLACE) && mcf_vm_manager_open(&m, PLACE "/home"));
    add_vm("one");
    add_vm("two");
    hashes();
    valid_names();
    changes();
    two_vms();
    trouble();
    many();
    progress();
    mcf_usb_free(&r);
    delete_all(PLACE);
    FINISH();
}
