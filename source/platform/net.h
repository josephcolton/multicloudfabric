/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_PLATFORM_NET_H
#define MCF_PLATFORM_NET_H

#include <stddef.h>
#include <stdint.h>

/* Hides the differences between Windows and POSIX sockets. */
#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET mcf_socket;
typedef WSAPOLLFD mcf_pollfd;
#define MCF_NO_SOCKET INVALID_SOCKET
#else
#include <poll.h>
typedef int mcf_socket;
typedef struct pollfd mcf_pollfd;
#define MCF_NO_SOCKET (-1)
#endif

#define MCF_IO_AGAIN (-1)  /* try again later */
#define MCF_IO_CLOSED (-2) /* closed by the other end, or failed */

int mcf_net_start(void);
void mcf_net_stop(void);

/* Listens on 127.0.0.1 only. Port 0 picks a free port; *port gets the result. */
mcf_socket mcf_net_listen(uint16_t *port);
/* Listens on a socket file. The path must not exist yet, and be short, such as only a name. */
mcf_socket mcf_net_listen_file(const char *path);
/* Connects to a program on this machine through a socket file. Its path may be long. */
mcf_socket mcf_net_connect_file(const char *path);
/* Returns MCF_NO_SOCKET if nobody is waiting. */
mcf_socket mcf_net_accept(mcf_socket listener);
void mcf_net_close(mcf_socket s);
/* Return a byte count, or one of the MCF_IO_ codes above. */
int mcf_net_receive(mcf_socket s, void *data, size_t length);
int mcf_net_send(mcf_socket s, const void *data, size_t length);
int mcf_net_poll(mcf_pollfd *fds, unsigned count, int timeout_ms);

#endif
