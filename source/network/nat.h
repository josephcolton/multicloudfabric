/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_NAT_H
#define MCF_NAT_H

#include <stddef.h>
#include <stdint.h>

#include "platform/net.h"

/* Internet access through this computer's own connection, using libslirp. It
 * needs no special rights, because libslirp uses ordinary sockets. */
typedef struct mcf_nat mcf_nat;
typedef void (*mcf_nat_deliver)(void *context, int device, const uint8_t *frame, size_t length);

/* 'network' is a /24 that no guest uses, for libslirp's own side. */
mcf_nat *mcf_nat_new(uint32_t network, int device, mcf_nat_deliver deliver, void *context);
void mcf_nat_free(mcf_nat *n);
/* A door into the lab instead: connections to a port of this computer reach port
 * 22 (SSH) of one guest, and seem to it to come from 'self', an address on its own
 * network. Nothing can go out through it. */
mcf_nat *mcf_nat_door(uint32_t guest, uint32_t self, uint32_t mask, mcf_nat_deliver deliver,
                      void *context);
/* Opens the port, for programs on this computer only. Returns 0 if it is in use. */
int mcf_nat_open_port(mcf_nat *n, int port, uint32_t guest);
uint32_t mcf_nat_dns(uint32_t network); /* where to send DNS queries */
void mcf_nat_send(mcf_nat *n, const uint8_t *frame, size_t length);

/* Adds sockets to a poll list before waiting, then handles them afterwards. */
void mcf_nat_before_poll(mcf_nat *n, mcf_pollfd *fds, int *count, int limit, int *timeout_ms);
void mcf_nat_after_poll(mcf_nat *n, const mcf_pollfd *fds, int failed);

#endif
