/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/net.h"
#include "platform/system.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <ws2tcpip.h>
#include <afunix.h>
typedef int socket_length;
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
typedef socklen_t socket_length;
#endif

int mcf_net_start(void)
{
#ifdef _WIN32
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
    signal(SIGPIPE, SIG_IGN);
    return 1;
#endif
}

void mcf_net_stop(void)
{
#ifdef _WIN32
    WSACleanup();
#endif
}

void mcf_net_close(mcf_socket s)
{
    if (s == MCF_NO_SOCKET)
        return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static int set_nonblocking(mcf_socket s)
{
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(s, (long)FIONBIO, &on) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

static int io_error(void)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINTR ? MCF_IO_AGAIN : MCF_IO_CLOSED;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR
               ? MCF_IO_AGAIN : MCF_IO_CLOSED;
#endif
}

mcf_socket mcf_net_listen(uint16_t *port)
{
    mcf_socket s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == MCF_NO_SOCKET)
        return s;

    int on = 1;
#ifdef _WIN32
    /* On Windows, SO_REUSEADDR would let another program take the port. */
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif

    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(*port);
    socket_length length = sizeof address;
    if (bind(s, (struct sockaddr *)&address, sizeof address) != 0 ||
        listen(s, 1) != 0 || !set_nonblocking(s) ||
        getsockname(s, (struct sockaddr *)&address, &length) != 0) {
        mcf_net_close(s);
        return MCF_NO_SOCKET;
    }
    *port = ntohs(address.sin_port);
    return s;
}

static int file_address(struct sockaddr_un *address, const char *path)
{
    memset(address, 0, sizeof *address);
    address->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof address->sun_path)
        return 0;
    memcpy(address->sun_path, path, strlen(path));
    return 1;
}

mcf_socket mcf_net_listen_file(const char *path)
{
    struct sockaddr_un address;
    if (!file_address(&address, path))
        return MCF_NO_SOCKET;
    mcf_socket s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == MCF_NO_SOCKET)
        return s;
    if (bind(s, (struct sockaddr *)&address, sizeof address) != 0 || listen(s, 4) != 0 ||
        !set_nonblocking(s)) {
        mcf_net_close(s);
        return MCF_NO_SOCKET;
    }
    return s;
}

static mcf_socket connect_file(const char *path)
{
    struct sockaddr_un address;
    if (!file_address(&address, path))
        return MCF_NO_SOCKET;
    mcf_socket s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == MCF_NO_SOCKET)
        return s;
    if (connect(s, (struct sockaddr *)&address, sizeof address) != 0 ||
        !set_nonblocking(s)) {
        mcf_net_close(s);
        return MCF_NO_SOCKET;
    }
    return s;
}

mcf_socket mcf_net_connect_file(const char *path)
{
    struct sockaddr_un address;
    char folder[MCF_PATH], name[40], brief[sizeof address.sun_path];
    const char *file = strrchr(path, '/');
    if (strlen(path) < sizeof address.sun_path)
        return connect_file(path);
    if (!file || !mcf_exists(path) || !mcf_path(folder, "%.*s", (int)(file - path), path))
        return MCF_NO_SOCKET;
    int number = mcf_short_name(name, folder);
    if (number < 0)
        return MCF_NO_SOCKET;
    int length = snprintf(brief, sizeof brief, "%s%s", name, file);
    mcf_socket s = length > 0 && (size_t)length < sizeof brief ? connect_file(brief) : MCF_NO_SOCKET;
    mcf_end_short_name(number, folder);
    return s;
}

mcf_socket mcf_net_accept(mcf_socket listener)
{
    mcf_socket s = accept(listener, NULL, NULL);
    if (s == MCF_NO_SOCKET)
        return s;
    /* Send small frames at once instead of batching them. This fails for
     * socket files, which never batch. */
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
    if (!set_nonblocking(s)) {
        mcf_net_close(s);
        return MCF_NO_SOCKET;
    }
    return s;
}

int mcf_net_receive(mcf_socket s, void *data, size_t length)
{
#ifdef _WIN32
    int n = recv(s, data, (int)length, 0);
#else
    int n = (int)recv(s, data, length, 0);
#endif
    if (n > 0)
        return n;
    return n == 0 ? MCF_IO_CLOSED : io_error();
}

int mcf_net_send(mcf_socket s, const void *data, size_t length)
{
#ifdef _WIN32
    int n = send(s, data, (int)length, 0);
#else
    int n = (int)send(s, data, length, 0);
#endif
    return n >= 0 ? n : io_error();
}

int mcf_net_poll(mcf_pollfd *fds, unsigned count, int timeout_ms)
{
#ifdef _WIN32
    return WSAPoll(fds, count, timeout_ms);
#else
    int n = poll(fds, count, timeout_ms);
    return n < 0 && errno == EINTR ? 0 : n;
#endif
}
