/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_IP6_H
#define MCF_IP6_H

#include <stdint.h>

/* IPv6 addresses, in the order of the bytes in a packet. */
typedef struct { uint8_t b[16]; } mcf_ip6;
enum { MCF_IP6_TEXT = 46 };

/* Reads one such as "fd00:1::1", or with its prefix, such as "fd00:1::1/64". They return 0 if it is none. */
int mcf_ip6_read(const char *s, mcf_ip6 *out);
int mcf_ip6_read_prefix(const char *s, mcf_ip6 *out, int *bits);
void mcf_ip6_format(char out[MCF_IP6_TEXT], const mcf_ip6 *ip); /* as RFC 5952 says */

int mcf_ip6_same(const mcf_ip6 *a, const mcf_ip6 *b);
int mcf_ip6_near(const mcf_ip6 *a, const mcf_ip6 *b, int bits); /* whether so many bits are the same */
mcf_ip6 mcf_ip6_network(const mcf_ip6 *ip, int bits); /* the rest is 0 */
int mcf_ip6_is_none(const mcf_ip6 *ip);  /* :: */
int mcf_ip6_is_local(const mcf_ip6 *ip); /* link-local, fe80::/10 */

/* An IPv4 address in the place of an IPv6 address, so that one table can hold both. */
mcf_ip6 mcf_ip6_from_ip(uint32_t ip);
int mcf_ip6_is_ip(const mcf_ip6 *ip, uint32_t *out); /* 'out' can be NULL */

#endif
