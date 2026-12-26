/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_MEASUREMENTS_H
#define MCF_MEASUREMENTS_H

#include "virtualization/vm.h"

/*
 * Reads a folder of metrics files, one for each hour, such as summary-20250202-0500.metrics.
 * Names can also end in .data. Of each file, only the round trip times in milliseconds
 * ("delay=") between regions of the network's clouds count. They are kept in the network's
 * own folder, so the files are not needed any more. A running network gets them at once.
 */
typedef struct {
    int files, pairs, missing_pairs; /* missing: of the network's regions, but in no file */
    int64_t first, last;             /* as in mcf_replay_minutes */
    int gaps;                        /* how often there is more than an hour between two files */
    int64_t kept;                    /* values that a file did not have, so the one before it stays */
    double least_ms, most_ms;        /* round trips */
} mcf_measurements;

int mcf_measurements_load(mcf_vm_manager *m, const char *id, const char *folder, mcf_measurements *out);

#endif
