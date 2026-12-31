/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_LAB_H
#define MCF_LAB_H

#include "topology/topology.h"
#include "virtualization/vm.h"

/*
 * Starts networks in the background and connects VMs to them. Each network
 * has a folder, <home>/networks/<id>/, whose id is the topology file's name
 * without its ending. Which VM is at which host is stored with the VM, so a
 * topology file can be shared and reused.
 */
typedef void (*mcf_lab_line)(void *context, char *line);

/* Turns a topology's file name into its id. */
int mcf_lab_id(mcf_vm_manager *m, const char *file, char id[MCF_NAME]);
/* Checks a topology file and keeps a copy to run from, so that editing the file
 * cannot disturb a running network. Replaces a stopped network of that name. */
int mcf_lab_open(mcf_vm_manager *m, const char *file, char id[MCF_NAME]);
/* Keeps a topology given as text, replacing a stopped network of that name. It
 * cannot use metrics files. */
int mcf_lab_save(mcf_vm_manager *m, const char *id, const char *text);
/* Keeps the manual routes and firewall rules of a running network for the next time it starts. */
int mcf_lab_keep(mcf_vm_manager *m, const char *id);
int mcf_lab_run(mcf_vm_manager *m, const char *id); /* starts an opened network */
int mcf_lab_start(mcf_vm_manager *m, const char *file, char id[MCF_NAME]); /* both */
int mcf_lab_stop(mcf_vm_manager *m, const char *id);
/* Forgets a stopped network. Its VMs, which must be off, get plain internet
 * access. The file it was opened from is not touched. */
int mcf_lab_delete(mcf_vm_manager *m, const char *id);
int mcf_lab_running(mcf_vm_manager *m, const char *id);
/* Loads the topology that a network runs from. */
int mcf_lab_load(mcf_vm_manager *m, const char *id, mcf_topology *t);
/* Sends a request to a running network, passing on each line of the answer. */
int mcf_lab_request(mcf_vm_manager *m, const char *id, const char *request, mcf_lab_line line,
                    void *context);
/* Pings from a test host or router in a running network, finds the way like
 * traceroute, or times how long a TCP port takes to answer.
 * 'to' is an address or a device, or "ipv6:" and a device for its IPv6 address. Passes on each line of the result,
 * until 'line' returns 0. Returns 1 if the target answered, also if only to say
 * that its port is closed. */
typedef int (*mcf_lab_result)(void *context, const char *line);
typedef enum { MCF_PING, MCF_TRACE, MCF_TCP_PING } mcf_lab_tool;
enum { MCF_USUAL_PORT = 22 }; /* the VMs of a lab often have SSH */
int mcf_lab_test(mcf_vm_manager *m, const char *id, const char *from, const char *to, mcf_lab_tool tool,
                 int port, mcf_lab_result line, void *context);
/* 'host' is an interface such as "client.int1", or "client" if it has one. */
int mcf_lab_attach(mcf_vm_manager *m, const char *id, const char *host, const char *vm);

#endif
