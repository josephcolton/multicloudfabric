/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_MOVE_H
#define MCF_MOVE_H

#include "virtualization/vm.h"

/*
 * Moves all VMs, images and networks to another folder, such as one on a bigger
 * disk. They find each other by their places in the folder, so they work there
 * as they did before.
 */
/* Bytes in the VMs, images and networks, and how many files. */
int64_t mcf_move_size(mcf_vm_manager *m, int *files);

typedef struct {
    /* Says how far it is, in bytes. Returning 0 ends it, and nothing has changed. */
    int (*progress)(void *context, int64_t done, int64_t total);
    /* Called once everything is in the new folder and was checked, before the old files are
     * deleted. Here the program remembers the new folder. Returning 0 undoes the move. */
    int (*use)(void *context, const char *folder);
    void *context;
} mcf_move_steps;

/* Moves everything to 'folder', which may not hold VMs, images or networks yet. All VMs and
 * networks must be off. If it fails, everything is still in the old folder. If it succeeds,
 * m->home is the new folder, and m->message is empty or says what could not be deleted. */
int mcf_move_home(mcf_vm_manager *m, const char *folder, const mcf_move_steps *steps);

/* Moves the disks of one VM, which must be off, to a new folder in 'folder', or back to the others
 * if that is NULL or m->home. The steps are the same. If it fails, nothing has changed. */
int mcf_move_vm(mcf_vm_manager *m, const char *name, const char *folder, const mcf_move_steps *steps);

#endif
