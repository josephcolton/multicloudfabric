/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_QMP_H
#define MCF_QMP_H

#include <stddef.h>

/* QMP is QEMU's management protocol: one JSON message per line. */
typedef struct mcf_qmp mcf_qmp;

typedef enum {
    MCF_QMP_OK,
    MCF_QMP_NOT_RUNNING, /* nothing is listening */
    MCF_QMP_NO_REPLY     /* QEMU is there but busy or stuck */
} mcf_qmp_status;

mcf_qmp_status mcf_qmp_open(const char *socket_path, mcf_qmp **out);
void mcf_qmp_close(mcf_qmp *q);
/* Runs a command and returns 1 on success. 'arguments' is a JSON object, or
 * NULL. 'reply' receives QEMU's whole reply line, which includes any error. */
int mcf_qmp_command(mcf_qmp *q, const char *command, const char *arguments,
                    char *reply, size_t size);

/* Writes text as a quoted JSON string. Returns 0 if it does not fit. */
int mcf_json_string(char *out, size_t size, const char *text);

#endif
