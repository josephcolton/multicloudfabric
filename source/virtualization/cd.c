/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "virtualization/cd.h"

#include <stdio.h>
#include <string.h>

#include "virtualization/qmp.h"

enum { LET_GO_MS = 6000 }; /* how long a VM may take to stop using a disc */

int mcf_cd_file(mcf_vm_manager *m, const char *name, char out[MCF_PATH])
{
    char path[MCF_PATH], line[MCF_PATH + 16];
    out[0] = '\0';
    FILE *f = mcf_vm_file(m, path, name, "cd.conf") ? fopen(path, "rb") : NULL;
    if (!f)
        return 0;
    const int ok = fgets(line, sizeof line, f) && !strcmp(line, "version=1\n") && fgets(line, sizeof line, f) &&
                   !strncmp(line, "disc=", 5);
    fclose(f);
    line[strcspn(line, "\r\n")] = '\0';
    return ok && mcf_path(out, "%s", line + 5) && out[0];
}

/* Remembers the disc, or that there is none. */
static int save(mcf_vm_manager *m, const char *name, const char *disc)
{
    char path[MCF_PATH], part[MCF_PATH];
    if (!mcf_vm_file(m, path, name, "cd.conf") || !mcf_vm_file(m, part, name, "cd.conf.new"))
        return 0;
    if (!disc)
        return mcf_remove_file(path) || mcf_vm_fail(m, "cannot delete %s", path);
    FILE *f = fopen(part, "wb");
    int ok = f && fprintf(f, "version=1\ndisc=%s\n", disc) > 0;
    if (f)
        ok = fclose(f) == 0 && ok;
    return (ok && mcf_remove_file(path) && mcf_rename(part, path)) || mcf_vm_fail(m, "cannot write %s", path);
}

/* Discs with files have a mark after the first 16 sectors of 2048 bytes. */
static int check_disc(mcf_vm_manager *m, const char *path)
{
    static const unsigned char raw[] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
    unsigned char start[sizeof raw] = {0}, mark[6] = {0};
    int64_t size;
    const mcf_file_kind kind = mcf_file_about(path, &size);
    if (kind == MCF_NO_FILE)
        return mcf_vm_fail(m, "there is no file %s", path);
    if (kind == MCF_FOLDER)
        return mcf_vm_fail(m, "%s is a folder. Choose an ISO file, or use the folder as a USB drive", path);
    FILE *f = fopen(path, "rb");
    if (!f)
        return mcf_vm_fail(m, "cannot read %s", path);
    const int read = fread(start, 1, sizeof start, f) == sizeof start;
    const int marked = read && fseek(f, 16 * 2048, SEEK_SET) == 0 && fread(mark, 1, sizeof mark, f) == sizeof mark &&
                       (!memcmp(mark + 1, "CD001", 5) || !memcmp(mark + 1, "BEA01", 5));
    fclose(f);
    if (read && !memcmp(start, raw, sizeof raw))
        return mcf_vm_fail(m, "%s is a raw copy of a CD, as in BIN and CUE files. Convert it to an ISO file first", path);
    return marked || mcf_vm_fail(m, "%s is not a copy of a CD or DVD that can be used. Choose an ISO file", path);
}

static int refused(mcf_vm_manager *m, const char *name, const char *reply)
{
    if (strstr(reply, "DeviceNotFound"))
        return mcf_vm_fail(m, "'%s' was started by an older MCFabric, so it has no drive for discs yet. Shut it down and start it "
                              "again", name);
    return mcf_vm_fail(m, "QEMU refused: %s", reply);
}

/* Takes out the disc and puts in another, if one is given. A VM that uses a disc locks the drive, and
 * is asked to let it go, as when someone presses the button of a real drive. */
static int change(mcf_vm_manager *m, const char *name, const char *disc, int anyway, int *in_use)
{
    char reply[4096], quoted[2 * MCF_PATH], arguments[2 * MCF_PATH + 128];
    mcf_qmp *q = mcf_vm_connect(m, name);
    if (!q)
        return 0;
    const int64_t deadline = mcf_clock_ms() + LET_GO_MS;
    int ok, locked;
    snprintf(arguments, sizeof arguments, "{\"id\":\"" MCF_CD_DEVICE "\",\"force\":%s}", anyway ? "true" : "false");
    while (!(ok = mcf_qmp_command(q, "eject", arguments, reply, sizeof reply)) && (locked = strstr(reply, "is locked") != NULL) &&
           mcf_clock_ms() < deadline)
        mcf_sleep(500);
    if (!ok) {
        *in_use = locked;
        if (locked)
            mcf_vm_fail(m, "'%s' is still using its disc. Unmount it there first", name);
        else
            refused(m, name, reply);
    } else if (disc) {
        ok = mcf_json_string(quoted, sizeof quoted, disc) || mcf_vm_fail(m, "the file name is too long: %s", disc);
        if (ok) {
            snprintf(arguments, sizeof arguments, "{\"id\":\"" MCF_CD_DEVICE "\",\"filename\":%s,\"format\":\"raw\","
                                                  "\"read-only-mode\":\"read-only\"}", quoted);
            ok = mcf_qmp_command(q, "blockdev-change-medium", arguments, reply, sizeof reply) || refused(m, name, reply);
        }
        if (!ok) { /* the one before is out already */
            mcf_vm_manager ignored = *m;
            save(&ignored, name, NULL);
        }
    }
    mcf_qmp_close(q);
    return ok;
}

static int insert_or_eject(mcf_vm_manager *m, const char *name, const char *disc, int anyway, int *in_use)
{
    mcf_vm vm;
    char now[MCF_PATH];
    int ignored;
    if (!in_use)
        in_use = &ignored;
    *in_use = 0;
    if (!mcf_vm_load(m, name, &vm))
        return 0;
    mcf_lock *lock = mcf_vm_lock(m, name);
    if (!lock)
        return 0;
    int ok = disc || mcf_cd_file(m, name, now) || mcf_vm_fail(m, "'%s' has no disc in its drive", name);
    if (ok && mcf_vm_get_state(m, name) != MCF_VM_STOPPED)
        ok = change(m, name, disc, anyway, in_use) || mcf_vm_get_state(m, name) == MCF_VM_STOPPED; /* just turned off */
    ok = ok && save(m, name, disc);
    mcf_lock_release(lock);
    return ok;
}

int mcf_cd_insert(mcf_vm_manager *m, const char *name, const char *file, int anyway, int *in_use)
{
    char path[MCF_PATH];
    if (in_use)
        *in_use = 0;
    if (!mcf_absolute_path(path, file))
        return mcf_vm_fail(m, "the file name is too long: %s", file);
    if (strpbrk(path, "\r\n"))
        return mcf_vm_fail(m, "that file has a name that cannot be used");
    if (!check_disc(m, path))
        return 0;
    if (!mcf_vm_plain_path(path))
        return mcf_vm_fail(m, "QEMU cannot open a file whose path has accented or other special letters; move it, for example "
                              "to C:/iso: %s", path);
    return insert_or_eject(m, name, path, anyway, in_use);
}

int mcf_cd_eject(mcf_vm_manager *m, const char *name, int anyway, int *in_use)
{
    return insert_or_eject(m, name, NULL, anyway, in_use);
}
