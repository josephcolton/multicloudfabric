/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_USB_H
#define MCF_USB_H

#include "common/fat.h"
#include "virtualization/vm.h"

/*
 * Lets a folder of this computer work as a USB drive in a VM. Plugging it in copies
 * the folder to a new drive, and unplugging it copies back what was changed in the VM.
 * The folder can be used meanwhile, also as the drive of other VMs: a file that was
 * changed in both places is never replaced. The one from the VM then gets a new name.
 *
 * While it is plugged in, the folder of the VM has usb.img (the drive) and usb.conf
 * (which folder it is, and what was in it). It stays plugged in when the VM is off.
 */
typedef struct {
    char folder[MCF_PATH];
    int canceled;        /* plugging in: nothing was changed */
    int skipped;         /* plugging in: what a USB drive cannot hold, or cannot be read */
    char first[MCF_PATH]; /* one of these */
    int written;         /* unplugging: files copied to the folder */
    int renamed;         /* those of them that got a new name */
    int in_use;          /* nothing was done, because the VM still has it mounted */
    int careful;         /* it was not unmounted, so no file in the folder was replaced */
    mcf_fat_list gone;   /* deleted in the VM, but still in the folder */
} mcf_usb_result;

/* What would be on the drive. */
typedef struct { int files; int64_t bytes; } mcf_usb_size;
/* Finds that without reading the files. Returns 0 if the folder cannot be a USB drive. */
int mcf_usb_measure(mcf_vm_manager *m, const char *folder, mcf_progress *progress, mcf_usb_size *size);

/* Both give a result that must be freed. Only plugging in can be canceled. */
int mcf_usb_plug(mcf_vm_manager *m, const char *name, const char *folder, mcf_progress *progress, mcf_usb_result *r);
typedef enum {
    MCF_USB_NORMAL,  /* only if the VM does not use it */
    MCF_USB_ANYWAY,  /* also if it does. What it did not write yet is lost */
    MCF_USB_DISCARD  /* without copying anything back */
} mcf_usb_way;
/* If the copying fails, the drive is kept, and this can be repeated. */
int mcf_usb_unplug(mcf_vm_manager *m, const char *name, mcf_usb_way way, mcf_progress *progress, mcf_usb_result *r);
/* Then also deletes in the folder what was deleted in the VM, except what was changed since.
 * Returns how many files and folders that were. */
int mcf_usb_delete_gone(const mcf_usb_result *r);
void mcf_usb_free(mcf_usb_result *r);

/* Finds which folder is plugged in. Returns 0 if there is none. */
int mcf_usb_folder(mcf_vm_manager *m, const char *name, char out[MCF_PATH]);

#endif
