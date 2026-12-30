/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_CD_H
#define MCF_CD_H

#include "virtualization/vm.h"

/*
 * Every VM has a CD and DVD drive, besides the one that holds an installer. A disc is
 * an ISO file of this computer, which stays where it is and is never changed. Several VMs
 * can have the same one. It stays in the drive when the VM is off: cd.conf says which it is.
 */

/* Puts a disc in, also while the VM runs, and takes out the one that was there. If the VM
 * still uses that one, this fails and sets in_use, unless 'anyway' is given. */
int mcf_cd_insert(mcf_vm_manager *m, const char *name, const char *file, int anyway, int *in_use);
int mcf_cd_eject(mcf_vm_manager *m, const char *name, int anyway, int *in_use);
/* Finds which disc is in the drive. Returns 0 if there is none. */
int mcf_cd_file(mcf_vm_manager *m, const char *name, char out[MCF_PATH]);

#endif
