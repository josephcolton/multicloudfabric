/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "virtualization/vm.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "virtualization/cd.h"
#include "virtualization/qmp.h"

#ifdef _WIN32
#define EXE ".exe"
#define PATH_SEPARATOR ';'
#else
#define EXE ""
#define PATH_SEPARATOR ':'
#endif

enum { DEFAULT_MEMORY = 2048, DEFAULT_CPUS = 2, DEFAULT_DISK_GB = 25, MAX_DISK_GB = 65536, START_MS = 20000 };

int mcf_vm_fail(mcf_vm_manager *m, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(m->message, sizeof m->message, format, args);
    va_end(args);
    return 0;
}

const char *mcf_vm_default_accel(void)
{
#ifdef _WIN32
    return "whpx";
#else
    return "kvm";
#endif
}

/* --- Finding things --------------------------------------------------- */

static int find_program(char out[MCF_PATH], const char *name)
{
    const char *folder = getenv("MCFABRIC_QEMU");
    if (folder) {
        if (mcf_path(out, "%s/%s" EXE, folder, name) && mcf_exists(out))
            return 1;
        out[0] = '\0';
        return 0;
    }
#ifdef _WIN32
    if (mcf_path(out, "C:/Program Files/qemu/%s" EXE, name) && mcf_exists(out))
        return 1;
#endif
    for (const char *p = getenv("PATH"); p && *p;) {
        const char *end = strchr(p, PATH_SEPARATOR);
        int length = end ? (int)(end - p) : (int)strlen(p);
        if (length > 0 && mcf_path(out, "%.*s/%s" EXE, length, p, name) && mcf_exists(out))
            return 1;
        p = end ? end + 1 : NULL;
    }
    out[0] = '\0';
    return 0;
}

int mcf_home_fits(mcf_vm_manager *m, const char *home)
{
    size_t length = 0;
    for (const char *p = home; *p; p++)
        length += (*p & 0xC0) != 0x80; /* counts characters, not bytes */
    return length <= MCF_HOME_MAX ||
           mcf_vm_fail(m, "the folder name is too long. It has %zu characters, and may have up to %d. "
                          "Choose a folder that is inside fewer others: %s", length, MCF_HOME_MAX, home);
}

int mcf_vm_manager_open(mcf_vm_manager *m, const char *home)
{
    char path[MCF_PATH];
    memset(m, 0, sizeof *m);
    if (!home || !*home)
        home = getenv("MCFABRIC_HOME");
    if (home && *home) {
        if (!mcf_absolute_path(m->home, home))
            return mcf_vm_fail(m, "the folder name is too long: %s", home);
    } else {
#ifdef _WIN32
        const char *user = getenv("LOCALAPPDATA");
        if (!user || !mcf_path(path, "%s/MCFabric", user))
#else
        const char *user = getenv("HOME");
        if (!user || !mcf_path(path, "%s/.local/share/mcfabric", user))
#endif
            return mcf_vm_fail(m, "cannot find your home folder; set MCFABRIC_HOME");
        mcf_absolute_path(m->home, path);
    }
    if (!mcf_home_fits(m, m->home))
        return 0;
    if (!mcf_path(path, "%s/images", m->home) || !mcf_make_dirs(path) ||
        !mcf_path(path, "%s/vms", m->home) || !mcf_make_dirs(path))
        return mcf_vm_fail(m, "cannot create folders in %s", m->home);
    find_program(m->qemu, "qemu-system-x86_64");
    find_program(m->qemu_img, "qemu-img");
    return 1;
}

static int need_qemu(mcf_vm_manager *m)
{
    if (m->qemu[0] && m->qemu_img[0])
        return 1;
    return mcf_vm_fail(m, "QEMU, which runs the virtual machines, was not found");
}

/* Names become folder names and host names, so they are kept simple. */
int mcf_valid_name(mcf_vm_manager *m, const char *name)
{
    static const char *const reserved[] = {"con", "prn", "aux", "nul"};
    size_t n = strlen(name);
    int ok = n > 0 && n < MCF_NAME && name[0] != '-' && name[n - 1] != '-';
    for (size_t i = 0; i < n; i++)
        ok = ok && (islower((unsigned char)name[i]) || isdigit((unsigned char)name[i]) ||
                    name[i] == '-');
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        ok = ok && strcmp(name, reserved[i]) != 0;
    if (n == 4 && (!strncmp(name, "com", 3) || !strncmp(name, "lpt", 3)))
        ok = 0;
    return ok ? 1 : mcf_vm_fail(m, "'%s' is not a valid name: use up to %d lowercase letters, "
                            "digits and hyphens", name, MCF_NAME - 1);
}

int mcf_vm_file(mcf_vm_manager *m, char out[MCF_PATH], const char *name, const char *file)
{
    if (mcf_path(out, "%s/vms/%s%s%s", m->home, name, *file ? "/" : "", file))
        return 1;
    return mcf_vm_fail(m, "the folder name is too long: %s", m->home);
}

static int find_vm(mcf_vm_manager *m, const char *name)
{
    char path[MCF_PATH];
    if (!mcf_valid_name(m, name) || !mcf_vm_file(m, path, name, "vm.conf"))
        return 0;
    return mcf_exists(path) ? 1 : mcf_vm_fail(m, "there is no VM named '%s'", name);
}

int mcf_vm_has_usb(mcf_vm_manager *m, const char *name)
{
    char path[MCF_PATH];
    return mcf_vm_file(m, path, name, "usb.conf") && mcf_exists(path);
}

mcf_lock *mcf_vm_lock(mcf_vm_manager *m, const char *name)
{
    char path[MCF_PATH];
    if (!mcf_path(path, "%s/vms/%s.lock", m->home, name)) {
        mcf_vm_fail(m, "the folder name is too long: %s", m->home);
        return NULL;
    }
    mcf_lock *lock = mcf_lock_take(path);
    if (!lock)
        mcf_vm_fail(m, "another command is working on '%s'; try again shortly", name);
    return lock;
}

/* --- Settings file ----------------------------------------------------- */

static int save_config(mcf_vm_manager *m, const mcf_vm *vm)
{
    char path[MCF_PATH], part[MCF_PATH];
    if (!mcf_vm_file(m, path, vm->name, "vm.conf") || !mcf_vm_file(m, part, vm->name, "vm.conf.new"))
        return 0;
    FILE *f = fopen(part, "w");
    if (!f)
        return mcf_vm_fail(m, "cannot write %s", part);
    fprintf(f, "# MCFabric virtual machine. Edit only while it is stopped.\n"
               "[vm]\nversion=1\nname=%s\nmemory=%u\ncpus=%u\nmac=%s\nnet=%s\naccel=%s\n"
               "base=%s\niso=%s\n",
            vm->name, vm->memory, vm->cpus, vm->mac, vm->net, vm->accel, vm->base, vm->iso);
    /* Only if used, so that MCFabric 0.1 can read the others. */
    if (vm->store[0])
        fprintf(f, "store=%s\n", vm->store);
    if (strcmp(vm->disk_type, "virtio") != 0)
        fprintf(f, "disk-type=%s\n", vm->disk_type);
    for (unsigned i = 0; i < MCF_EXTRA_DISKS; i++)
        if (vm->extra[i])
            fprintf(f, "disk%u=%u\n", i + 2, vm->extra[i]);
    int ok = !ferror(f);
    if (fclose(f) != 0 || !ok || !mcf_remove_file(path) || !mcf_rename(part, path))
        return mcf_vm_fail(m, "cannot write %s", path);
    return 1;
}

static int copy_text(char *out, size_t size, const char *text)
{
    size_t n = strlen(text);
    if (n >= size)
        return 0;
    memcpy(out, text, n + 1);
    return 1;
}

static int read_number(const char *text, unsigned low, unsigned high, unsigned *out)
{
    char *end;
    unsigned long n = strtoul(text, &end, 10);
    if (!isdigit((unsigned char)text[0]) || *end || n < low || n > high)
        return 0;
    *out = (unsigned)n;
    return 1;
}

static int valid_mac(const char *s)
{
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? s[i] != ':' : !isxdigit((unsigned char)s[i]))
            return 0;
    return s[17] == '\0';
}

/* The folder has the VM's name, so that it holds only the disks of this one. */
static int valid_store(const char *path, const char *name)
{
    const char *slash = strrchr(path, '/');
    return slash && slash != path && !strcmp(slash + 1, name);
}

static int valid_disk_type(const char *s) { return !strcmp(s, "scsi") || !strcmp(s, "virtio"); }

/* "nat", "none", or a place in a network such as "small-lan/client.int1". */
static int valid_net(const char *s)
{
    const char *slash = strchr(s, '/');
    if (!slash)
        return !strcmp(s, "nat") || !strcmp(s, "none");
    for (const char *p = s; *p; p++)
        if (p != slash && !isalnum((unsigned char)*p) && !strchr("-_.", *p))
            return 0;
    return slash != s && slash[1] && s[0] != '.' && slash[1] != '.';
}

int mcf_vm_load(mcf_vm_manager *m, const char *name, mcf_vm *vm)
{
    char path[MCF_PATH], line[MCF_PATH + 64];
    int number = 0, version = 0;
    memset(vm, 0, sizeof *vm);
    copy_text(vm->disk_type, sizeof vm->disk_type, "virtio");
    if (!find_vm(m, name) || !mcf_vm_file(m, path, name, "vm.conf"))
        return 0;
    FILE *f = fopen(path, "r");
    if (!f)
        return mcf_vm_fail(m, "cannot read %s", path);
    while (fgets(line, sizeof line, f)) {
        number++;
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || line[0] == '#' || !strcmp(line, "[vm]"))
            continue;
        char *value = strchr(line, '=');
        int ok = value != NULL;
        if (ok) {
            *value++ = '\0';
            if (!strcmp(line, "version"))
                ok = version = !strcmp(value, "1");
            else if (!strcmp(line, "name"))
                ok = !strcmp(value, name) && copy_text(vm->name, sizeof vm->name, value);
            else if (!strcmp(line, "memory"))
                ok = read_number(value, 128, 1048576, &vm->memory);
            else if (!strcmp(line, "cpus"))
                ok = read_number(value, 1, 64, &vm->cpus);
            else if (!strcmp(line, "mac"))
                ok = valid_mac(value) && copy_text(vm->mac, sizeof vm->mac, value);
            else if (!strcmp(line, "net"))
                ok = valid_net(value) &&
                     copy_text(vm->net, sizeof vm->net, value);
            else if (!strcmp(line, "accel"))
                ok = (!strcmp(value, "whpx") || !strcmp(value, "kvm") ||
                      !strcmp(value, "tcg")) && copy_text(vm->accel, sizeof vm->accel, value);
            else if (!strcmp(line, "base"))
                ok = copy_text(vm->base, sizeof vm->base, value);
            else if (!strcmp(line, "iso"))
                ok = copy_text(vm->iso, sizeof vm->iso, value);
            else if (!strcmp(line, "store"))
                ok = valid_store(value, name) && copy_text(vm->store, sizeof vm->store, value);
            else if (!strcmp(line, "disk-type"))
                ok = valid_disk_type(value) && copy_text(vm->disk_type, sizeof vm->disk_type, value);
            else if (!strncmp(line, "disk", 4) && line[4] >= '2' && line[4] < '2' + MCF_EXTRA_DISKS && !line[5])
                ok = read_number(value, 1, MAX_DISK_GB, &vm->extra[line[4] - '2']);
            else
                ok = 0;
        }
        if (!ok) {
            fclose(f);
            return mcf_vm_fail(m, "%s line %d is not valid", path, number);
        }
    }
    fclose(f);
    if (!version || !vm->name[0] || !vm->memory || !vm->cpus || !vm->mac[0] ||
        !vm->net[0] || !vm->accel[0])
        return mcf_vm_fail(m, "%s is missing a setting", path);
    return 1;
}

static int write_text(mcf_vm_manager *m, const char *path, const char *format, ...)
{
    va_list args;
    FILE *f = fopen(path, "wb");
    if (!f)
        return mcf_vm_fail(m, "cannot write %s", path);
    va_start(args, format);
    vfprintf(f, format, args);
    va_end(args);
    int ok = !ferror(f);
    return (fclose(f) == 0 && ok) ? 1 : mcf_vm_fail(m, "cannot write %s", path);
}

/* --- Disks and images --------------------------------------------------- */

typedef struct { char format[32]; uint64_t size; int has_backing; } disk_info;

static int inspect_disk(mcf_vm_manager *m, const char *path, disk_info *info)
{
    char output[8192];
    const char *argv[] = {m->qemu_img, "info", path, NULL};
    memset(info, 0, sizeof *info);
    if (!mcf_exists(path))
        return mcf_vm_fail(m, "there is no file %s", path);
    if (mcf_run(argv, NULL, output, sizeof output) != 0)
        return mcf_vm_fail(m, "QEMU cannot read %s: %s", path, output);
    /* Match whole lines, since a file's own name also appears here. */
    for (char *line = strtok(output, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *bytes;
        if (!strncmp(line, "file format: ", 13))
            copy_text(info->format, sizeof info->format, line + 13);
        else if (!strncmp(line, "virtual size: ", 14) && (bytes = strrchr(line, '(')) != NULL)
            info->size = strtoull(bytes + 1, NULL, 10);
        else if (!strncmp(line, "backing file: ", 14) || !strncmp(line, "data file: ", 11))
            info->has_backing = 1;
        else if (!strncmp(line, "Child node", 10))
            break; /* details of inner layers follow */
    }
    if (!info->format[0] || !info->size)
        return mcf_vm_fail(m, "cannot understand the disk %s", path);
    return 1;
}

static int valid_image_name(mcf_vm_manager *m, const char *name)
{
    size_t n = strlen(name);
    int ok = n > 0 && n < 200 && name[0] != '.' && name[0] != '-';
    for (size_t i = 0; i < n; i++)
        ok = ok && (isalnum((unsigned char)name[i]) || strchr("._-", name[i]));
    return ok ? 1 : mcf_vm_fail(m, "'%s' is not a valid image name: use letters, digits, "
                            "dots, hyphens and underscores", name);
}

static int find_image(mcf_vm_manager *m, const char *name, char out[256])
{
    char path[MCF_PATH];
    static const char *const endings[] = {"", ".qcow2"};
    if (!valid_image_name(m, name))
        return 0;
    for (int i = 0; i < 2; i++) {
        if (snprintf(out, 256, "%s%s", name, endings[i]) < 256 &&
            mcf_path(path, "%s/images/%s", m->home, out) && mcf_exists(path))
            return 1;
    }
    return mcf_vm_fail(m, "there is no image named '%s'", name);
}

/* A system may start only from the type of disk that it was installed on, so an image made from
 * a VM comes with a note of that. */
static int image_note(mcf_vm_manager *m, char out[MCF_PATH], const char *file)
{
    return mcf_path(out, "%s/images/.%s.disk-type", m->home, file) ||
           mcf_vm_fail(m, "the folder name is too long: %s", m->home);
}

static void image_disk_type(mcf_vm_manager *m, const char *file, char out[8])
{
    char path[MCF_PATH], text[16] = "";
    if (image_note(m, path, file) && mcf_exists(path))
        mcf_read_text(path, text, sizeof text);
    text[strcspn(text, "\r\n")] = '\0';
    copy_text(out, 8, valid_disk_type(text) ? text : "virtio");
}

/* Copies a disk into images/ as one self-contained read-only file. */
static int store_image(mcf_vm_manager *m, const char *source, const char *format,
                       const char *name, const char *disk_type, const char *folder)
{
    char path[MCF_PATH], part[MCF_PATH], note[MCF_PATH], output[4096], file[256];
    size_t n = strlen(name);
    if (!valid_image_name(m, name))
        return 0;
    snprintf(file, sizeof file, "%s%s", name,
             n > 6 && !strcmp(name + n - 6, ".qcow2") ? "" : ".qcow2");
    if (!mcf_path(path, "%s/images/%s", m->home, file) ||
        !mcf_path(part, "%s/images/%s.part", m->home, file))
        return mcf_vm_fail(m, "the folder name is too long: %s", m->home);
    if (mcf_exists(path))
        return mcf_vm_fail(m, "an image named '%s' already exists", file);
    /* An old note may be left from an image that was deleted by hand. */
    if (!image_note(m, note, file))
        return 0;
    if (!mcf_remove_file(note))
        return mcf_vm_fail(m, "cannot replace %s", note);
    if (strcmp(disk_type, "virtio") != 0 && !write_text(m, note, "%s\n", disk_type))
        return 0;
    /* Compressing makes this several times faster as well as smaller. */
    const char *argv[] = {m->qemu_img, "convert", "-f", format, "-O", "qcow2", "-c",
                          "-o", "compression_type=zstd", "-W", "-m", "16", source, part, NULL};
    if (mcf_run(argv, folder, output, sizeof output) != 0) {
        mcf_remove_file(part);
        mcf_remove_file(note);
        return mcf_vm_fail(m, "copying the disk failed: %s", output);
    }
    if (!mcf_rename(part, path)) {
        mcf_remove_file(part);
        mcf_remove_file(note);
        return mcf_vm_fail(m, "cannot create %s", path);
    }
    mcf_make_read_only(path);
    return 1;
}

int mcf_image_add(mcf_vm_manager *m, const char *file, const char *name)
{
    char path[MCF_PATH], own_name[256];
    disk_info info;
    if (!need_qemu(m))
        return 0;
    if (!mcf_absolute_path(path, file))
        return mcf_vm_fail(m, "the file name is too long: %s", file);
    if (!inspect_disk(m, path, &info))
        return 0;
    /* Such a disk could name any file on this computer as its other layer. */
    if (info.has_backing)
        return mcf_vm_fail(m, "%s depends on another file, so it cannot be added", path);
    if (!name) {
        const char *last = strrchr(path, '/');
        snprintf(own_name, sizeof own_name, "%.200s", last ? last + 1 : path);
        char *dot = strrchr(own_name, '.');
        if (dot && dot != own_name)
            *dot = '\0';
        name = own_name;
    }
    return store_image(m, path, info.format, name, "virtio", NULL);
}

/* The file of a disk, which are numbered from 1. */
static const char *disk_file(unsigned number)
{
    static const char *const files[] = {"disk.qcow2", "disk2.qcow2", "disk3.qcow2", "disk4.qcow2", "disk5.qcow2"};
    return files[number - 1];
}

/* Where a disk is. Commands that also read its image must run in the VM's own folder. */
static int disk_path(mcf_vm_manager *m, char out[MCF_PATH], const mcf_vm *vm, unsigned number)
{
    if (!vm->store[0])
        return mcf_vm_file(m, out, vm->name, disk_file(number));
    if (!mcf_exists(vm->store))
        return mcf_vm_fail(m, "the disks of '%s' are in %s, which was not found. If that is on another drive, "
                              "connect it and try again", vm->name, vm->store);
    return mcf_path(out, "%s/%s", vm->store, disk_file(number)) ||
           mcf_vm_fail(m, "the folder name is too long: %s", vm->store);
}

int mcf_vm_disk_path(mcf_vm_manager *m, const mcf_vm *vm, unsigned number, char out[MCF_PATH])
{
    return disk_path(m, out, vm, number);
}

int mcf_vm_save(mcf_vm_manager *m, const mcf_vm *vm) { return save_config(m, vm); }

/* How the first disk says where its image is. Never an absolute path, so that the home folder can be moved. */
static void image_place(const mcf_vm *vm, char out[MCF_PATH])
{
    if (!vm->store[0])
        mcf_path(out, "../../images/%s", vm->base);
    else /* Written like this, it is looked for from the VM's own folder and not from the disk's. */
        mcf_path(out, "json:{\"driver\":\"qcow2\",\"file\":{\"driver\":\"file\","
                      "\"filename\":\"../../images/%s\"}}", vm->base);
}

int mcf_vm_link_image(mcf_vm_manager *m, const mcf_vm *vm)
{
    char folder[MCF_PATH], path[MCF_PATH], image[MCF_PATH], output[4096];
    if (!vm->base[0])
        return 1;
    if (!need_qemu(m) || !mcf_vm_file(m, folder, vm->name, "") || !disk_path(m, path, vm, 1))
        return 0;
    image_place(vm, image);
    const char *argv[] = {m->qemu_img, "rebase", "-q", "-u", "-f", "qcow2", "-F", "qcow2", "-b", image, path, NULL};
    return mcf_run(argv, folder, output, sizeof output) == 0 || mcf_vm_fail(m, "QEMU refused: %s", output);
}

/* The first disk holds only what differs from the image, if there is one. The others start empty. */
static int make_disk(mcf_vm_manager *m, const mcf_vm *vm, unsigned number, uint64_t size)
{
    char folder[MCF_PATH], path[MCF_PATH], backing[MCF_PATH], bytes[32], output[4096];
    const char *argv[12];
    int n = 0;
    if (!mcf_vm_file(m, folder, vm->name, "") || !disk_path(m, path, vm, number))
        return 0;
    snprintf(bytes, sizeof bytes, "%llu", (unsigned long long)size);
    image_place(vm, backing);
    argv[n++] = m->qemu_img;
    argv[n++] = "create";
    argv[n++] = "-q";
    argv[n++] = "-f";
    argv[n++] = "qcow2";
    if (vm->base[0] && number == 1) {
        argv[n++] = "-F";
        argv[n++] = "qcow2";
        argv[n++] = "-b";
        argv[n++] = backing;
    }
    argv[n++] = path;
    argv[n++] = bytes;
    argv[n] = NULL;
    if (mcf_run(argv, folder, output, sizeof output) != 0)
        return mcf_vm_fail(m, "cannot create the disk: %s", output);
    return 1;
}

/* --- Creating ------------------------------------------------------------ */

/* Settings that a cloud image reads when it first starts. */
static int write_seed(mcf_vm_manager *m, const mcf_vm *vm, const char *password)
{
    char path[MCF_PATH], quoted[1024];
    if (!mcf_json_string(quoted, sizeof quoted, password))
        return mcf_vm_fail(m, "the password is too long");
    return mcf_vm_file(m, path, vm->name, "seed") &&
           (mcf_make_dir(path) || mcf_vm_fail(m, "cannot create %s", path)) &&
           mcf_vm_file(m, path, vm->name, "seed/user-data") &&
           write_text(m, path, "#cloud-config\npassword: %s\nchpasswd: {expire: false}\n"
                               "ssh_pwauth: true\n", quoted) &&
           mcf_vm_file(m, path, vm->name, "seed/meta-data") &&
           write_text(m, path, "instance-id: %s-%s\nlocal-hostname: %s\n",
                      vm->name, vm->mac + 9, vm->name);
}

static int remove_vm_files(mcf_vm_manager *m, const char *name, const char *store)
{
    /* vm.conf goes last, so an interrupted delete can be repeated. Only known
     * files are removed; anything the user added keeps the folder in place. */
    static const char *const files[] = {
        "seed/user-data", "seed/meta-data", "console.log", "qemu.log", "qmp.sock", "vm.conf.new", "screen.png",
        "usb.img", "usb.img.new", "usb.conf.new", "cd.conf", "cd.conf.new"};
    char path[MCF_PATH];
    if (store[0] && mcf_exists(store)) {
        for (unsigned i = 1; i <= MCF_EXTRA_DISKS + 1; i++)
            if (!mcf_path(path, "%s/%s", store, disk_file(i)) || !mcf_remove_file(path))
                return mcf_vm_fail(m, "cannot delete %s", path);
        if (!mcf_remove_dir(store))
            return mcf_vm_fail(m, "%s holds files that MCFabric did not create; "
                           "move them, then delete again", store);
    }
    for (unsigned i = 1; i <= MCF_EXTRA_DISKS + 1; i++)
        if (!mcf_vm_file(m, path, name, disk_file(i)) || !mcf_remove_file(path))
            return mcf_vm_fail(m, "cannot delete %s", path);
    for (size_t i = 0; i < sizeof files / sizeof *files; i++)
        if (!mcf_vm_file(m, path, name, files[i]) || !mcf_remove_file(path))
            return mcf_vm_fail(m, "cannot delete %s", path);
    mcf_vm_file(m, path, name, "seed");
    if (mcf_exists(path) && !mcf_remove_dir(path))
        return mcf_vm_fail(m, "%s holds files that MCFabric did not create; "
                       "move them, then delete again", path);
    if (!mcf_vm_file(m, path, name, "vm.conf") || !mcf_remove_file(path))
        return mcf_vm_fail(m, "cannot delete %s", path);
    mcf_vm_file(m, path, name, "");
    if (!mcf_remove_dir(path))
        return mcf_vm_fail(m, "the VM was deleted, but %s still holds files that "
                       "MCFabric did not create", path);
    return 1;
}

typedef struct { mcf_vm_manager *m; const char *mac; int used; } mac_search;

static void compare_mac(const char *name, void *context)
{
    mac_search *s = context;
    mcf_vm other;
    char path[MCF_PATH];
    if (mcf_path(path, "%s/vms/%s/vm.conf", s->m->home, name) && mcf_exists(path) &&
        mcf_vm_load(s->m, name, &other) && !strcmp(other.mac, s->mac))
        s->used = 1;
}

static int choose_mac(mcf_vm_manager *m, char out[18])
{
    char vms[MCF_PATH];
    mac_search search = {m, out, 1};
    mcf_path(vms, "%s/vms", m->home);
    while (search.used) {
        unsigned char r[3];
        if (!mcf_random(r, sizeof r))
            return mcf_vm_fail(m, "the system gave no random numbers");
        snprintf(out, 18, "52:54:00:%02x:%02x:%02x", r[0], r[1], r[2]);
        search.used = 0;
        mcf_list_dir(vms, compare_mac, &search);
    }
    return 1;
}

/* On Windows, QEMU cannot open paths with accented letters, except inside its own folder. */
int mcf_vm_plain_path(const char *path)
{
#ifdef _WIN32
    for (const char *p = path; *p; p++)
        if ((unsigned char)*p > 126)
            return 0;
#else
    (void)path;
#endif
    return 1;
}

int mcf_vm_check_store(mcf_vm_manager *m, const char *folder)
{
#ifdef _WIN32
    enum { LONGEST = 200 }; /* Windows allows 259 with the names of the VM and its disk */
#else
    enum { LONGEST = 900 };
#endif
    char path[MCF_PATH];
    const size_t n = strlen(m->home);
    if (!mcf_absolute_path(path, folder) || strlen(path) > LONGEST)
        return mcf_vm_fail(m, "the folder name is too long: %s", folder);
    for (const char *p = path; *p; p++)
        if ((unsigned char)*p < 32)
            return mcf_vm_fail(m, "that folder has a name that cannot be used");
    if (!mcf_vm_plain_path(path))
        return mcf_vm_fail(m, "QEMU cannot open disks in a folder whose name has accented or other special "
                              "letters; choose another one: %s", path);
    if (mcf_same_path(path, m->home, n) && (!path[n] || path[n] == '/'))
        return mcf_vm_fail(m, "%s is where virtual machines are kept anyway; choose a folder outside it", path);
    int64_t size;
    if (mcf_file_about(path, &size) == MCF_FILE)
        return mcf_vm_fail(m, "%s is not a folder", path);
    return 1;
}

int mcf_vm_choose_store(mcf_vm_manager *m, mcf_vm *vm, const char *folder)
{
    char parent[MCF_PATH];
    vm->store[0] = '\0';
    if (!folder || !*folder)
        return 1;
    if (!mcf_absolute_path(parent, folder))
        return mcf_vm_fail(m, "the folder name is too long: %s", folder);
    size_t n = strlen(parent);
    while (n > 1 && parent[n - 1] == '/' && parent[n - 2] != ':')
        parent[--n] = '\0';
    if (n == strlen(m->home) && mcf_same_path(parent, m->home, n))
        return 1;
    return mcf_vm_check_store(m, parent) &&
           (mcf_path(vm->store, "%s%s%s", parent, parent[n - 1] == '/' ? "" : "/", vm->name) ||
            mcf_vm_fail(m, "the folder name is too long: %s", parent));
}

int mcf_vm_make_store(mcf_vm_manager *m, const mcf_vm *vm)
{
    char above[MCF_PATH];
    if (mcf_exists(vm->store))
        return mcf_vm_fail(m, "there is already a folder %s. Choose another name or another folder", vm->store);
    mcf_path(above, "%s", vm->store);
    *strrchr(above, '/') = '\0';
    return ((!strchr(above, '/') || mcf_make_dirs(above)) && mcf_make_dir(vm->store)) ||
           mcf_vm_fail(m, "cannot create %s", vm->store);
}

int mcf_vm_create(mcf_vm_manager *m, mcf_vm *vm, unsigned disk_gb, const char *password)
{
    char path[MCF_PATH], file[256], parent[MCF_PATH];
    disk_info info;
    uint64_t size = (uint64_t)(disk_gb ? disk_gb : DEFAULT_DISK_GB) << 30;
    if (!need_qemu(m) || !mcf_valid_name(m, vm->name))
        return 0;
    if (!vm->base[0] == !vm->iso[0])
        return mcf_vm_fail(m, "give either an image (--base) or an installer (--iso)");
    if (password && !vm->base[0])
        return mcf_vm_fail(m, "a password can only be set for a cloud image");
    if (vm->base[0]) {
        if (!find_image(m, vm->base, file))
            return 0;
        copy_text(vm->base, sizeof vm->base, file);
        if (!mcf_path(path, "%s/images/%s", m->home, file) || !inspect_disk(m, path, &info))
            return 0;
        if (strcmp(info.format, "qcow2") != 0 || info.has_backing)
            return mcf_vm_fail(m, "'%s' cannot be used directly; add it as an "
                           "image instead of copying it into the folder", file);
        if (info.size > size)
            size = info.size;
        if (!vm->disk_type[0])
            image_disk_type(m, file, vm->disk_type);
    } else {
        if (!mcf_absolute_path(path, vm->iso))
            return mcf_vm_fail(m, "the file name is too long: %s", vm->iso);
        if (!mcf_exists(path))
            return mcf_vm_fail(m, "there is no file %s", path);
        if (!mcf_vm_plain_path(path))
            return mcf_vm_fail(m, "QEMU cannot open an installer whose path has accented or "
                           "other special letters; move it, for example to C:/iso: %s", path);
        copy_text(vm->iso, sizeof vm->iso, path);
    }
    if (!vm->disk_type[0]) /* so that disks have the names that most instructions use */
        copy_text(vm->disk_type, sizeof vm->disk_type, "scsi");
    if (!valid_disk_type(vm->disk_type))
        return mcf_vm_fail(m, "'%s' is not a type of disk", vm->disk_type);
    if (!vm->memory)
        vm->memory = DEFAULT_MEMORY;
    if (!vm->cpus)
        vm->cpus = DEFAULT_CPUS;
    if (!vm->net[0])
        copy_text(vm->net, sizeof vm->net, "nat");
    if (strchr(vm->net, '/') && mcf_vm_find_by_net(m, vm->net, vm->name, file))
        return mcf_vm_fail(m, "'%s' is already there; detach it first", file);
    if (!vm->accel[0])
        copy_text(vm->accel, sizeof vm->accel, mcf_vm_default_accel());

    mcf_path(parent, "%s", vm->store);
    if (!mcf_vm_choose_store(m, vm, parent))
        return 0;

    mcf_lock *lock = mcf_vm_lock(m, vm->name);
    if (!lock)
        return 0;
    int ok = mcf_vm_file(m, path, vm->name, "");
    if (ok && !mcf_make_dir(path)) {
        mcf_vm_fail(m, mcf_exists(path) ? "a VM named '%s' already exists"
                                 : "cannot create a folder for '%s'", vm->name);
        ok = 0;
    } else if (ok) {
        /* If the folder is not made here, it is not deleted either. */
        const int stored = !vm->store[0] || mcf_vm_make_store(m, vm);
        ok = stored && choose_mac(m, vm->mac) && make_disk(m, vm, 1, size) &&
             (!password || write_seed(m, vm, password)) && save_config(m, vm);
        if (!ok) {
            mcf_vm_manager ignored = *m; /* keep the first error message */
            remove_vm_files(&ignored, vm->name, stored ? vm->store : "");
        }
    }
    mcf_lock_release(lock);
    return ok;
}

/* --- Running --------------------------------------------------------------- */

static mcf_qmp_status connect_vm(mcf_vm_manager *m, const char *name, mcf_qmp **q)
{
    char path[MCF_PATH];
    *q = NULL;
    return mcf_vm_file(m, path, name, "qmp.sock") ? mcf_qmp_open(path, q) : MCF_QMP_NOT_RUNNING;
}

mcf_vm_state mcf_vm_get_state(mcf_vm_manager *m, const char *name)
{
    mcf_qmp *q;
    char reply[4096];
    mcf_qmp_status status = connect_vm(m, name, &q);
    if (status == MCF_QMP_NOT_RUNNING)
        return MCF_VM_STOPPED;
    mcf_vm_state state = MCF_VM_NOT_RESPONDING;
    if (q && mcf_qmp_command(q, "query-status", NULL, reply, sizeof reply))
        state = strstr(reply, "\"running\": true") ? MCF_VM_RUNNING : MCF_VM_PAUSED;
    mcf_qmp_close(q);
    return state;
}

static int need_stopped(mcf_vm_manager *m, const char *name)
{
    return mcf_vm_get_state(m, name) == MCF_VM_STOPPED
               ? 1 : mcf_vm_fail(m, "'%s' is running; shut it down first", name);
}

/* QEMU separates options with commas, so commas in file names are doubled. */
static int option_path(char out[MCF_PATH], const char *before, const char *path,
                       const char *after)
{
    char escaped[MCF_PATH];
    size_t n = 0;
    for (; *path; path++) {
        if (n + 3 > sizeof escaped)
            return 0;
        escaped[n++] = *path;
        if (*path == ',')
            escaped[n++] = ',';
    }
    escaped[n] = '\0';
    return mcf_path(out, "%s%s%s", before, escaped, after);
}

/* Starts QEMU and waits until it answers, or explains why it did not. QEMU
 * runs inside 'folder' and is given names relative to it, because on Windows
 * it cannot open paths with accented letters. */
static int launch(mcf_vm_manager *m, const char *const argv[], const char *folder,
                  const char *socket_path, const char *log, mcf_qmp **q)
{
    char output[1024];
    if (!mcf_remove_file(socket_path))
        return mcf_vm_fail(m, "cannot replace %s", socket_path);
    mcf_process *p = mcf_spawn(argv, folder, log);
    if (!p)
        return mcf_vm_fail(m, "cannot start %s", argv[0]);
    int64_t deadline = mcf_clock_ms() + START_MS;
    *q = NULL;
    while (!*q && mcf_process_running(p) && mcf_clock_ms() < deadline) {
        mcf_sleep(50);
        if (mcf_exists(socket_path))
            mcf_qmp_open(socket_path, q);
    }
    if (!*q) {
        int stuck = mcf_process_running(p);
        if (stuck)
            mcf_process_kill(p);
        mcf_read_text(log, output, sizeof output);
        mcf_vm_fail(m, stuck ? "QEMU started but did not respond: %s" : "QEMU stopped at once: %s",
             output);
    }
    mcf_process_release(p);
    return *q != NULL;
}

/* QEMU 9.2 replaced this option with one that counts milliseconds. */
static const char *reconnect_option(mcf_vm_manager *m)
{
    char output[1024];
    int major = 0, minor = 0;
    const char *argv[] = {m->qemu, "--version", NULL};
    const char *v = mcf_run(argv, NULL, output, sizeof output) == 0
                        ? strstr(output, "version ") : NULL;
    if (v && sscanf(v, "version %d.%d", &major, &minor) == 2 &&
        (major < 9 || (major == 9 && minor < 2)))
        return "reconnect=1";
    return "reconnect-ms=500";
}

int mcf_vm_start(mcf_vm_manager *m, const char *name, int headless)
{
    mcf_vm vm;
    char folder[MCF_PATH], cd[MCF_PATH], disc[MCF_PATH], path[MCF_PATH], log[MCF_PATH];
    char nic[128], netdev[MCF_PATH], memory[16], cpus[16], stored[MCF_PATH], options[64];
    char drives[MCF_EXTRA_DISKS + 1][MCF_PATH], disks[MCF_EXTRA_DISKS + 1][80];
    const char *argv[96];
    int n = 0, ok = 0;
    if (!need_qemu(m) || !mcf_vm_load(m, name, &vm))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    if (!lock)
        return 0;
    if (!need_stopped(m, name))
        goto done;
    if (vm.base[0] && (!mcf_path(path, "%s/images/%s", m->home, vm.base) || !mcf_exists(path))) {
        mcf_vm_fail(m, "'%s' needs the image %s, which is missing", name, vm.base);
        goto done;
    }
    if (vm.iso[0] && !mcf_exists(vm.iso)) {
        mcf_vm_fail(m, "the installer %s is missing. Put it back, or eject it from '%s' if "
                "it is no longer needed", vm.iso, name);
        goto done;
    }
    const int has_disc = mcf_cd_file(m, name, path);
    if (has_disc && !mcf_exists(path)) {
        mcf_vm_fail(m, "the disc in the drive of '%s' is missing. Put its file back, or eject it: %s", name, path);
        goto done;
    }
    if (!option_path(disc, "if=none,id=disc,media=cdrom,format=raw,read-only=on,file=", path, ""))
        goto done;
    for (unsigned i = 0; i <= MCF_EXTRA_DISKS; i++) {
        if (i && !vm.extra[i - 1])
            continue;
        if (!disk_path(m, path, &vm, i + 1))
            goto done;
        if (!mcf_exists(path)) {
            mcf_vm_fail(m, i ? "disk %u of '%s' is missing. Put its file back, or remove that disk from the settings: %s"
                             : "disk %u of '%s' is missing. Put its file back: %s", i + 1, name, path);
            goto done;
        }
    }
    snprintf(memory, sizeof memory, "%u", vm.memory);
    snprintf(cpus, sizeof cpus, "%u", vm.cpus);
    if (!mcf_vm_file(m, folder, name, "") || !mcf_vm_file(m, log, name, "qemu.log") ||
        !mcf_vm_file(m, path, name, "seed") ||
        !option_path(cd, "media=cdrom,format=raw,read-only=on,file=", vm.iso, ""))
        goto done;
    int has_seed = mcf_exists(path);
    if (!mcf_vm_file(m, path, name, "qmp.sock"))
        goto done;

    argv[n++] = m->qemu;
    argv[n++] = "-name";      argv[n++] = vm.name;
    argv[n++] = "-nodefaults";
    argv[n++] = "-machine";   argv[n++] = "q35";
    argv[n++] = "-accel";     argv[n++] = vm.accel;
    argv[n++] = "-cpu";       argv[n++] = "max";
    argv[n++] = "-m";         argv[n++] = memory;
    argv[n++] = "-smp";       argv[n++] = cpus;
    argv[n++] = "-boot";      argv[n++] = "order=cd"; /* disk, then CD */
    const int scsi = !strcmp(vm.disk_type, "scsi");
    for (unsigned i = 0; i <= MCF_EXTRA_DISKS; i++) {
        if (i && !vm.extra[i - 1])
            continue;
        snprintf(options, sizeof options, scsi ? ",format=qcow2,discard=unmap,if=none,id=disk%u" :
                                                 ",format=qcow2,discard=unmap,if=virtio", i + 1);
        if (!disk_path(m, stored, &vm, i + 1) ||
            !option_path(drives[i], "file=", vm.store[0] ? stored : disk_file(i + 1), options))
            goto done;
        argv[n++] = "-drive"; argv[n++] = drives[i];
    }
    if (vm.iso[0]) {
        argv[n++] = "-drive"; argv[n++] = cd;
    }
    /* The drive for other discs is always there, so that one can be put in later. */
    if (has_disc) {
        argv[n++] = "-drive"; argv[n++] = disc;
    }
    argv[n++] = "-device";
    argv[n++] = has_disc ? "ide-cd,id=" MCF_CD_DEVICE ",bus=ide.1,drive=disc" : "ide-cd,id=" MCF_CD_DEVICE ",bus=ide.1";
    const int usb = mcf_vm_has_usb(m, name);
    if (usb) { /* named so that it can be unplugged later */
        argv[n++] = "-blockdev";
        argv[n++] = "driver=raw,node-name=" MCF_USB_NODE ",file.driver=file,file.filename=usb.img";
    }
    if (has_seed) {
        argv[n++] = "-drive";
        argv[n++] = "file.driver=vvfat,file.dir=seed,file.label=CIDATA,format=raw,"
                    "if=virtio,read-only=on";
    }
    if (strcmp(vm.net, "none") != 0) {
        /* Either QEMU's own NAT, or a cable to an MCFabric network, which QEMU
         * plugs in again by itself if the network is restarted. */
        if (!strcmp(vm.net, "nat"))
            mcf_path(netdev, "user,id=net0,ipv6=off");
        else if (!mcf_path(netdev, "stream,id=net0,server=off,addr.type=unix,"
                                   "addr.path=../../networks/%s.sock,%s", vm.net,
                           reconnect_option(m)))
            goto done;
        snprintf(nic, sizeof nic, "virtio-net-pci,netdev=net0,mac=%s", vm.mac);
        argv[n++] = "-netdev"; argv[n++] = netdev;
        argv[n++] = "-device"; argv[n++] = nic;
    }
    argv[n++] = "-device";    argv[n++] = "VGA";
    argv[n++] = "-device";    argv[n++] = "qemu-xhci";
    argv[n++] = "-device";    argv[n++] = "usb-tablet"; /* mouse follows the pointer */
    if (usb) {
        argv[n++] = "-device"; argv[n++] = "usb-storage,id=" MCF_USB_DEVICE ",drive=" MCF_USB_NODE ",removable=on";
    }
    /* After the network card, whose name in Linux depends on its place. */
    if (scsi) {
        argv[n++] = "-device"; argv[n++] = "virtio-scsi-pci,id=scsi";
    }
    for (unsigned i = 0; scsi && i <= MCF_EXTRA_DISKS; i++) {
        if (i && !vm.extra[i - 1])
            continue;
        snprintf(disks[i], sizeof disks[i], "scsi-hd,bus=scsi.0,scsi-id=%u,drive=disk%u,serial=disk%u", i, i + 1, i + 1);
        argv[n++] = "-device"; argv[n++] = disks[i];
    }
    argv[n++] = "-serial";    argv[n++] = "file:console.log";
    argv[n++] = "-qmp";       argv[n++] = "unix:qmp.sock,server=on,wait=off";
    argv[n++] = "-display";
    /* Closing the window must not cut the VM's power. */
    argv[n++] = headless ? "none" : "gtk,window-close=off";
    argv[n] = NULL;

    mcf_qmp *q;
    ok = launch(m, argv, folder, path, log, &q);
    mcf_qmp_close(ok ? q : NULL);
done:
    mcf_lock_release(lock);
    return ok;
}

mcf_qmp *mcf_vm_connect(mcf_vm_manager *m, const char *name)
{
    mcf_qmp *q = NULL;
    if (!find_vm(m, name))
        return NULL;
    mcf_qmp_status status = connect_vm(m, name, &q);
    if (status == MCF_QMP_NOT_RUNNING)
        mcf_vm_fail(m, "'%s' is not running", name);
    else if (status == MCF_QMP_NO_REPLY)
        mcf_vm_fail(m, "'%s' is running but QEMU is not responding", name);
    return q;
}

static int wait_stopped(mcf_vm_manager *m, const char *name, unsigned seconds)
{
    int64_t deadline = mcf_clock_ms() + (int64_t)seconds * 1000;
    do {
        if (mcf_vm_get_state(m, name) == MCF_VM_STOPPED)
            return 1;
        mcf_sleep(300);
    } while (mcf_clock_ms() < deadline);
    return 0;
}

int mcf_vm_shutdown(mcf_vm_manager *m, const char *name, unsigned wait_seconds)
{
    char reply[4096];
    for (unsigned waited = 0;; waited += 10) {
        mcf_qmp *q = mcf_vm_connect(m, name);
        if (!q) /* it may have stopped just now */
            return waited && mcf_vm_get_state(m, name) == MCF_VM_STOPPED;
        int ok = mcf_qmp_command(q, "system_powerdown", NULL, reply, sizeof reply);
        mcf_qmp_close(q);
        if (!ok && !waited)
            return mcf_vm_fail(m, "QEMU refused: %s", reply);
        if (!wait_seconds)
            return 1;
        unsigned left = wait_seconds - waited;
        if (wait_stopped(m, name, left < 10 ? left : 10))
            return 1;
        if (left <= 10)
            return mcf_vm_fail(m, "'%s' has not shut down after %u seconds. It may still be starting, "
                               "or waiting for an answer on its screen. If it stays "
                               "stuck, stop it, which cuts its power", name, wait_seconds);
    }
}

int mcf_vm_stop(mcf_vm_manager *m, const char *name)
{
    char reply[4096];
    mcf_qmp *q = mcf_vm_connect(m, name);
    if (!q)
        return 0;
    /* QEMU may close the connection before its reply arrives. */
    mcf_qmp_command(q, "quit", NULL, reply, sizeof reply);
    mcf_qmp_close(q);
    return wait_stopped(m, name, 15) ? 1 : mcf_vm_fail(m, "'%s' did not stop", name);
}

int mcf_vm_screenshot(mcf_vm_manager *m, const char *name, const char *file)
{
    char path[MCF_PATH], reply[4096];
    mcf_qmp *q = mcf_vm_connect(m, name);
    if (!q)
        return 0;
    int ok = mcf_qmp_command(q, "screendump",
                             "{\"filename\":\"screen.png\",\"format\":\"png\"}",
                             reply, sizeof reply);
    mcf_qmp_close(q);
    if (!ok)
        return mcf_vm_fail(m, "QEMU refused: %s", reply);
    if (!mcf_vm_file(m, path, name, "screen.png"))
        return 0;
    ok = mcf_copy_file(path, file);
    mcf_remove_file(path);
    return ok ? 1 : mcf_vm_fail(m, "cannot write %s", file);
}

/* --- Changing stopped VMs ------------------------------------------------- */

int mcf_image_save(mcf_vm_manager *m, const char *name, const char *image)
{
    char path[MCF_PATH], folder[MCF_PATH];
    mcf_vm vm;
    if (!need_qemu(m) || !mcf_vm_load(m, name, &vm))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    int ok = lock && need_stopped(m, name) && disk_path(m, path, &vm, 1) && mcf_vm_file(m, folder, name, "") &&
             store_image(m, path, "qcow2", image, vm.disk_type, folder);
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_reset(mcf_vm_manager *m, const char *name)
{
    mcf_vm vm;
    char path[MCF_PATH];
    disk_info info;
    if (!need_qemu(m) || !mcf_vm_load(m, name, &vm))
        return 0;
    if (!vm.base[0])
        return mcf_vm_fail(m, "'%s' was installed from an ISO, so it has no image to go back to", name);
    mcf_lock *lock = mcf_vm_lock(m, name);
    int ok = lock && need_stopped(m, name) && disk_path(m, path, &vm, 1);
    if (ok) {
        char image[MCF_PATH];
        /* Check everything the new disk needs before removing the old one. */
        ok = mcf_path(image, "%s/images/%s", m->home, vm.base) &&
             inspect_disk(m, image, &info) && inspect_disk(m, path, &info);
        if (ok && !mcf_remove_file(path))
            ok = mcf_vm_fail(m, "cannot delete %s", path);
        ok = ok && make_disk(m, &vm, 1, info.size);
        /* This replaces the file. */
        for (unsigned i = 0; ok && i < MCF_EXTRA_DISKS; i++)
            if (vm.extra[i])
                ok = make_disk(m, &vm, i + 2, (uint64_t)vm.extra[i] << 30);
    }
    mcf_lock_release(lock);
    return ok;
}

/* --- Snapshots ------------------------------------------------------------- */

/* QEMU also accepts a snapshot's number in place of its name, so a name must not look like one. */
static int valid_snapshot_name(mcf_vm_manager *m, const char *name)
{
    const size_t n = strlen(name);
    int ok = n > 0 && n < MCF_SNAPSHOT_NAME && isalnum((unsigned char)name[0]) && name[n - 1] != ' ', digits = 1;
    for (size_t i = 0; i < n; i++) {
        ok = ok && (unsigned char)name[i] < 128 && (isalnum((unsigned char)name[i]) || strchr(" ._,()-", name[i]));
        digits = digits && isdigit((unsigned char)name[i]);
    }
    return ok && !digits ? 1 : mcf_vm_fail(m, "'%s' is not a valid name for a snapshot: use up to %d letters, digits, spaces "
                                       "and simple signs, not only digits", name, MCF_SNAPSHOT_NAME - 1);
}

static int read_snapshots(mcf_vm_manager *m, const mcf_vm *vm, unsigned disk, mcf_snapshot out[MCF_MAX_SNAPSHOTS])
{
    enum { LIMIT = 1 << 17 };
    char path[MCF_PATH];
    if (!need_qemu(m) || !disk_path(m, path, vm, disk))
        return -1;
    /* -U: a running VM has the disk open. */
    const char *argv[] = {m->qemu_img, "info", "-U", "--output=json", "-f", "qcow2", path, NULL};
    char *output = malloc(LIMIT);
    int count = 0;
    if (!output || mcf_run(argv, NULL, output, LIMIT) != 0) {
        mcf_vm_fail(m, "QEMU cannot read %s: %s", path, output ? output : "no memory");
        free(output);
        return -1;
    }
    /* One line for each value. The depth tells this disk's own list from those of others below it. */
    int inside = 0;
    mcf_snapshot now = {"", 0};
    for (char *line = strtok(output, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        const char *text = line + strspn(line, " ");
        if (!inside) {
            inside = text - line == 4 && !strncmp(text, "\"snapshots\": [", 14) && !strchr(text, ']');
        } else if (text - line == 4) {
            break;
        } else if (!strncmp(text, "\"name\": \"", 9)) {
            snprintf(now.name, sizeof now.name, "%.*s", (int)strcspn(text + 9, "\""), text + 9);
        } else if (!strncmp(text, "\"date-sec\": ", 12)) {
            now.when = strtoll(text + 12, NULL, 10);
        } else if (*text == '}' && count < MCF_MAX_SNAPSHOTS) {
            out[count++] = now;
        }
    }
    free(output);
    return count;
}

/* The first disk has all snapshots of the VM. */
int mcf_vm_snapshots(mcf_vm_manager *m, const char *name, mcf_snapshot out[MCF_MAX_SNAPSHOTS])
{
    mcf_vm vm;
    return mcf_vm_load(m, name, &vm) ? read_snapshots(m, &vm, 1, out) : -1;
}

static int has_snapshot(const mcf_snapshot *all, int count, const char *snapshot)
{
    for (int i = 0; i < count; i++)
        if (!strcmp(all[i].name, snapshot))
            return 1;
    return 0;
}

static int run_snapshot(mcf_vm_manager *m, const mcf_vm *vm, unsigned disk, const char *option, const char *snapshot)
{
    char path[MCF_PATH], folder[MCF_PATH], output[4096];
    const char *argv[] = {m->qemu_img, "snapshot", option, snapshot, path, NULL};
    return disk_path(m, path, vm, disk) && mcf_vm_file(m, folder, vm->name, "") &&
           (mcf_run(argv, folder, output, sizeof output) == 0 || mcf_vm_fail(m, "QEMU refused: %s", output));
}

/* Does something to the disks with one snapshot, which must exist or not. The first disk is last,
 * so if this is interrupted, it can be repeated. */
static int change_snapshot(mcf_vm_manager *m, const char *name, const char *snapshot, const char *option)
{
    mcf_vm vm;
    if (!valid_snapshot_name(m, snapshot) || !need_qemu(m) || !mcf_vm_load(m, name, &vm))
        return 0;
    mcf_snapshot *all = malloc(MCF_MAX_SNAPSHOTS * sizeof *all);
    mcf_lock *lock = all ? mcf_vm_lock(m, name) : NULL;
    const int count = lock && need_stopped(m, name) ? mcf_vm_snapshots(m, name, all) : -1, take = option[1] == 'c';
    int ok = count >= 0;
    if (ok && has_snapshot(all, count, snapshot) == take)
        ok = mcf_vm_fail(m, take ? "'%s' already has a snapshot named '%s'" : "'%s' has no snapshot named '%s'", name, snapshot);
    if (ok && take && count == MCF_MAX_SNAPSHOTS)
        ok = mcf_vm_fail(m, "'%s' has %d snapshots already; delete one first", name, count);
    for (unsigned disk = MCF_EXTRA_DISKS + 1; ok && disk > 1; disk--) {
        if (!vm.extra[disk - 2])
            continue;
        const int n = read_snapshots(m, &vm, disk, all);
        ok = n >= 0;
        const int found = ok && has_snapshot(all, n, snapshot);
        if (ok && take && found) /* left by one that was interrupted */
            ok = run_snapshot(m, &vm, disk, "-d", snapshot);
        if (ok && (take || found))
            ok = run_snapshot(m, &vm, disk, option, snapshot);
    }
    ok = ok && run_snapshot(m, &vm, 1, option, snapshot);
    mcf_lock_release(lock);
    free(all);
    return ok;
}

int mcf_vm_snapshot_take(mcf_vm_manager *m, const char *name, const char *snapshot) { return change_snapshot(m, name, snapshot, "-c"); }
int mcf_vm_snapshot_restore(mcf_vm_manager *m, const char *name, const char *snapshot) { return change_snapshot(m, name, snapshot, "-a"); }
int mcf_vm_snapshot_delete(mcf_vm_manager *m, const char *name, const char *snapshot) { return change_snapshot(m, name, snapshot, "-d"); }

typedef struct { mcf_vm_manager *m; const char *name, *net; char other[MCF_NAME]; } net_search;

static void compare_net(const char *name, void *context)
{
    net_search *s = context;
    mcf_vm vm;
    char path[MCF_PATH];
    if (strcmp(name, s->name) != 0 &&
        mcf_path(path, "%s/vms/%s/vm.conf", s->m->home, name) && mcf_exists(path) &&
        mcf_vm_load(s->m, name, &vm) && !strcmp(vm.net, s->net))
        copy_text(s->other, sizeof s->other, name);
}

int mcf_vm_find_by_net(mcf_vm_manager *m, const char *net, const char *except, char out[MCF_NAME])
{
    char vms[MCF_PATH];
    net_search search = {m, except, net, ""};
    mcf_path(vms, "%s/vms", m->home);
    mcf_list_dir(vms, compare_net, &search);
    copy_text(out, MCF_NAME, search.other);
    return out[0] != '\0';
}

int mcf_vm_set_net(mcf_vm_manager *m, const char *name, const char *net)
{
    mcf_vm vm;
    char other[MCF_NAME];
    if (!mcf_vm_load(m, name, &vm))
        return 0;
    if (!valid_net(net) || strlen(net) >= sizeof vm.net)
        return mcf_vm_fail(m, "'%s' is not a network connection", net);
    if (strchr(net, '/') && mcf_vm_find_by_net(m, net, name, other))
        return mcf_vm_fail(m, "'%s' is already there; detach it first", other);
    mcf_lock *lock = mcf_vm_lock(m, name);
    copy_text(vm.net, sizeof vm.net, net);
    int ok = lock && need_stopped(m, name) && save_config(m, &vm);
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_set_hardware(mcf_vm_manager *m, const char *name, unsigned memory, unsigned cpus)
{
    mcf_vm vm;
    if (memory < 128 || memory > 1048576 || cpus < 1 || cpus > 64)
        return mcf_vm_fail(m, "that amount of memory or processors is not possible");
    if (!mcf_vm_load(m, name, &vm))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    vm.memory = memory;
    vm.cpus = cpus;
    int ok = lock && need_stopped(m, name) && save_config(m, &vm);
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_eject(mcf_vm_manager *m, const char *name)
{
    mcf_vm vm;
    if (!mcf_vm_load(m, name, &vm))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    vm.iso[0] = '\0';
    int ok = lock && need_stopped(m, name) && save_config(m, &vm);
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_add_disk(mcf_vm_manager *m, const char *name, unsigned number, unsigned gb)
{
    mcf_vm vm;
    char path[MCF_PATH];
    if (gb < 1 || gb > MAX_DISK_GB || number == 1 || number > MCF_EXTRA_DISKS + 1)
        return mcf_vm_fail(m, "a disk can have 1 to %d GB, and be number 2 to %d", MAX_DISK_GB, MCF_EXTRA_DISKS + 1);
    if (!need_qemu(m))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    int ok = lock && mcf_vm_load(m, name, &vm) && need_stopped(m, name);
    for (unsigned i = 0; ok && !number && i < MCF_EXTRA_DISKS; i++)
        if (!vm.extra[i])
            number = i + 2;
    if (ok && (!number || vm.extra[number - 2]))
        ok = number ? mcf_vm_fail(m, "'%s' already has a disk %u", name, number)
                    : mcf_vm_fail(m, "'%s' already has %d disks, which is the most it can have", name, MCF_EXTRA_DISKS + 1);
    if (ok) {
        vm.extra[number - 2] = gb;
        ok = make_disk(m, &vm, number, (uint64_t)gb << 30);
        if (ok && !save_config(m, &vm)) {
            ok = 0;
            if (disk_path(m, path, &vm, number))
                mcf_remove_file(path);
        }
    }
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_remove_disk(mcf_vm_manager *m, const char *name, unsigned number)
{
    mcf_vm vm;
    char path[MCF_PATH];
    if (number == 1)
        return mcf_vm_fail(m, "'%s' starts from disk 1, so it cannot be removed", name);
    mcf_lock *lock = mcf_vm_lock(m, name);
    int ok = lock && mcf_vm_load(m, name, &vm) && need_stopped(m, name);
    if (ok && (number < 2 || number > MCF_EXTRA_DISKS + 1 || !vm.extra[number - 2]))
        ok = mcf_vm_fail(m, "'%s' has no disk %u", name, number);
    if (ok) {
        /* First the settings: a file that is left over does no harm, but a missing one does. */
        vm.extra[number - 2] = 0;
        ok = disk_path(m, path, &vm, number) && save_config(m, &vm) &&
             (mcf_remove_file(path) || mcf_vm_fail(m, "cannot delete %s", path));
    }
    mcf_lock_release(lock);
    return ok;
}

void mcf_vm_disk_device(const mcf_vm *vm, unsigned number, char out[12])
{
    char letter = 'a';
    for (unsigned i = 2; i <= number && i <= MCF_EXTRA_DISKS + 1; i++)
        if (i == number || vm->extra[i - 2])
            letter++;
    snprintf(out, 12, "/dev/%cd%c", strcmp(vm->disk_type, "scsi") ? 'v' : 's', letter);
}

int mcf_vm_delete(mcf_vm_manager *m, const char *name)
{
    mcf_vm vm;
    if (!find_vm(m, name))
        return 0;
    mcf_vm_load(m, name, &vm); /* also deletes one whose other settings are damaged */
    mcf_lock *lock = mcf_vm_lock(m, name);
    int ok = lock && need_stopped(m, name);
    if (ok && mcf_vm_has_usb(m, name))
        ok = mcf_vm_fail(m, "'%s' has a USB drive plugged in. Unplug it first, which copies its files back to their folder", name);
    ok = ok && remove_vm_files(m, name, vm.store);
    mcf_lock_release(lock);
    return ok;
}

int mcf_vm_test_accel(mcf_vm_manager *m, const char *accel)
{
    char socket_path[MCF_PATH], log[MCF_PATH], reply[4096];
    if (!need_qemu(m))
        return 0;
    if (!mcf_path(socket_path, "%s/check.sock", m->home) ||
        !mcf_path(log, "%s/check.log", m->home))
        return mcf_vm_fail(m, "the folder name is too long: %s", m->home);
    const char *argv[] = {m->qemu, "-nodefaults", "-machine", "q35", "-accel", accel,
                          "-cpu", "max", "-m", "128", "-display", "none", "-qmp",
                          "unix:check.sock,server=on,wait=off", NULL};
    mcf_qmp *q;
    int ok = launch(m, argv, m->home, socket_path, log, &q);
    if (ok) {
        mcf_qmp_command(q, "quit", NULL, reply, sizeof reply);
        mcf_qmp_close(q);
    }
    mcf_remove_file(socket_path);
    mcf_remove_file(log);
    return ok;
}
