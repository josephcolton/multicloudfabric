/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_VM_H
#define MCF_VM_H

#include <stddef.h>

#include "platform/system.h"

/*
 * Manages QEMU virtual machines kept in folders:
 *
 *   <home>/images/          disks that new VMs can start from
 *   <home>/vms/<name>/      vm.conf (settings), disk.qcow2, other disks, logs
 *
 * The disks of a VM can be in a folder elsewhere, such as on another drive.
 *
 * A VM made from an image stores only its changes, so its image must stay in
 * place and unmodified. QEMU keeps running after the calling program exits;
 * whether a VM is running is found by asking QEMU itself.
 */
#define MCF_NAME 41
enum { MCF_EXTRA_DISKS = 4 };

typedef struct {
    char message[1536]; /* why the last call failed */
    char home[MCF_PATH];
    char qemu[MCF_PATH], qemu_img[MCF_PATH]; /* empty if not found */
} mcf_vm_manager;

typedef struct {
    char name[MCF_NAME];
    char base[256];      /* file in images/, or empty */
    char iso[MCF_PATH];  /* installer in the CD drive, or empty */
    char store[MCF_PATH]; /* folder of its disks if they are elsewhere, or empty */
    char mac[18], accel[8];
    char net[104];       /* "nat", "none", or network/host.interface */
    char disk_type[8];   /* "scsi": /dev/sda, sdb... or "virtio": /dev/vda, vdb... */
    unsigned memory, cpus; /* memory in MB */
    unsigned extra[MCF_EXTRA_DISKS]; /* other disks, disk2.qcow2 and so on: GB, or 0 if none */
} mcf_vm;

typedef enum { MCF_VM_STOPPED, MCF_VM_RUNNING, MCF_VM_PAUSED, MCF_VM_NOT_RESPONDING } mcf_vm_state;

/* Records why something failed, and returns 0. */
int mcf_vm_fail(mcf_vm_manager *m, const char *format, ...);
int mcf_valid_name(mcf_vm_manager *m, const char *name);

/* home may be NULL for the default. Functions return 1 on success. */
int mcf_vm_manager_open(mcf_vm_manager *m, const char *home);
int mcf_home_fits(mcf_vm_manager *m, const char *home); /* or its name is too long */

/* Tests that QEMU can really start with hardware acceleration. */
int mcf_vm_test_accel(mcf_vm_manager *m, const char *accel);
const char *mcf_vm_default_accel(void);

/* Copies a disk into images/. 'name' may be NULL to use the file's own name. */
int mcf_image_add(mcf_vm_manager *m, const char *file, const char *name);
/* Makes an image from a stopped VM's first disk. */
int mcf_image_save(mcf_vm_manager *m, const char *vm, const char *name);

/* Empty or zero settings get defaults. disk_gb is a minimum size. password,
 * if given, sets up a cloud image: login "ubuntu" and the VM's name as host.
 * If vm->store is given, its disks go in a new folder there, with the VM's name. */
int mcf_vm_create(mcf_vm_manager *m, mcf_vm *vm, unsigned disk_gb, const char *password);
/* Whether disks can be kept in a folder. */
int mcf_vm_check_store(mcf_vm_manager *m, const char *folder);
/* Sets vm->store to a folder for this VM there, or to none if that is NULL or m->home. */
int mcf_vm_choose_store(mcf_vm_manager *m, mcf_vm *vm, const char *folder);
int mcf_vm_load(mcf_vm_manager *m, const char *name, mcf_vm *vm);
mcf_vm_state mcf_vm_get_state(mcf_vm_manager *m, const char *name);
int mcf_vm_start(mcf_vm_manager *m, const char *name, int headless);
/* Asks the guest to shut down, as if its power button were pressed. A guest
 * that is still starting ignores that, so it asks again every 10 seconds while
 * it waits. With 0 seconds, it asks once and does not wait. */
int mcf_vm_shutdown(mcf_vm_manager *m, const char *name, unsigned wait_seconds);
int mcf_vm_stop(mcf_vm_manager *m, const char *name); /* like pulling the plug */
int mcf_vm_reset(mcf_vm_manager *m, const char *name); /* back to its image, without its snapshots */

/* A snapshot keeps what was on the disks at some time. It is inside their files, and takes
 * space only for what is changed later. Settings such as the memory are not part of it. */
enum { MCF_SNAPSHOT_NAME = 61, MCF_MAX_SNAPSHOTS = 100 };
typedef struct {
    char name[MCF_SNAPSHOT_NAME];
    int64_t when; /* seconds since 1970 */
} mcf_snapshot;
/* Lists them, oldest first, also while the VM runs. Returns how many there are, or -1. */
int mcf_vm_snapshots(mcf_vm_manager *m, const char *name, mcf_snapshot out[MCF_MAX_SNAPSHOTS]);
/* For the others, the VM must be off. Going back loses everything since, but no snapshots.
 * A disk that was added after the snapshot stays as it is. */
int mcf_vm_snapshot_take(mcf_vm_manager *m, const char *name, const char *snapshot);
int mcf_vm_snapshot_restore(mcf_vm_manager *m, const char *name, const char *snapshot);
int mcf_vm_snapshot_delete(mcf_vm_manager *m, const char *name, const char *snapshot);
/* Changes where a stopped VM's network cable goes. */
int mcf_vm_set_net(mcf_vm_manager *m, const char *name, const char *net);
/* Finds the VM, other than 'except', that is connected at a place. */
int mcf_vm_find_by_net(mcf_vm_manager *m, const char *net, const char *except,
                       char out[MCF_NAME]);
/* Changes a stopped VM. */
int mcf_vm_set_hardware(mcf_vm_manager *m, const char *name, unsigned memory, unsigned cpus);
int mcf_vm_eject(mcf_vm_manager *m, const char *name);
/* Adds an empty disk to a stopped VM, or deletes one. They are numbered from 2; adding
 * number 0 takes the first that is free. */
int mcf_vm_add_disk(mcf_vm_manager *m, const char *name, unsigned number, unsigned gb);
int mcf_vm_remove_disk(mcf_vm_manager *m, const char *name, unsigned number);
/* The file of a disk that the VM has. */
int mcf_vm_disk_path(mcf_vm_manager *m, const mcf_vm *vm, unsigned number, char out[MCF_PATH]);
/* Makes the folder vm->store, which may not exist yet, and those above it. */
int mcf_vm_make_store(mcf_vm_manager *m, const mcf_vm *vm);
/* For moving disks, by who holds the lock of the VM: writes its settings, and after its disk was
 * copied to where they say, tells the copy where its image is. */
int mcf_vm_save(mcf_vm_manager *m, const mcf_vm *vm);
int mcf_vm_link_image(mcf_vm_manager *m, const mcf_vm *vm);
/* What Linux in the VM calls a disk, such as /dev/sdb. Disk 1 is the one it starts from. */
void mcf_vm_disk_device(const mcf_vm *vm, unsigned number, char out[12]);
/* If the folder of its disks is missing, as on a drive that is not connected, they are left there. */
int mcf_vm_delete(mcf_vm_manager *m, const char *name);
/* For what works on a VM: the path of a file in its folder; a lock, so that no two commands change
 * it at once, or NULL; and a connection to a VM that should be running, or NULL. */
int mcf_vm_file(mcf_vm_manager *m, char out[MCF_PATH], const char *name, const char *file);
mcf_lock *mcf_vm_lock(mcf_vm_manager *m, const char *name);
struct mcf_qmp *mcf_vm_connect(mcf_vm_manager *m, const char *name);
/* Whether a USB drive is plugged in, and what QEMU calls it. See usb.h. */
int mcf_vm_has_usb(mcf_vm_manager *m, const char *name);
#define MCF_USB_NODE "usb"
#define MCF_USB_DEVICE "usb-drive"
/* What QEMU calls the drive for discs. See cd.h. */
#define MCF_CD_DEVICE "cd-drive"
/* Whether QEMU can open a file outside the folder of the VM. */
int mcf_vm_plain_path(const char *path);
int mcf_vm_screenshot(mcf_vm_manager *m, const char *name, const char *file);

#endif
