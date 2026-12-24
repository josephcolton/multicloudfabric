/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "virtualization/qmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/net.h"
#include "platform/system.h"

enum { REPLY_MS = 10000, GREETING_MS = 3000 };

struct mcf_qmp {
    mcf_socket socket;
    unsigned next_id;
    size_t used;
    char data[65536];
};

/* Waits for one line, removing it from the buffer. */
static int read_line(mcf_qmp *q, char *line, size_t size, int64_t deadline)
{
    for (;;) {
        char *end = memchr(q->data, '\n', q->used);
        if (end) {
            size_t length = (size_t)(end - q->data) + 1;
            size_t keep = length < size ? length : size;
            memcpy(line, q->data, keep);
            line[keep - 1] = '\0';
            memmove(q->data, end + 1, q->used - length);
            q->used -= length;
            return 1;
        }
        int64_t left = deadline - mcf_clock_ms();
        if (left <= 0 || q->used == sizeof q->data)
            return 0;
        mcf_pollfd fd = {.fd = q->socket, .events = POLLIN};
        if (mcf_net_poll(&fd, 1, (int)left) <= 0)
            continue;
        int n = mcf_net_receive(q->socket, q->data + q->used, sizeof q->data - q->used);
        if (n > 0)
            q->used += (size_t)n;
        else if (n == MCF_IO_CLOSED)
            return 0;
    }
}

mcf_qmp_status mcf_qmp_open(const char *socket_path, mcf_qmp **out)
{
    char line[4096];
    *out = NULL;
    mcf_socket s = mcf_net_connect_file(socket_path);
    if (s == MCF_NO_SOCKET)
        return MCF_QMP_NOT_RUNNING;
    mcf_qmp *q = calloc(1, sizeof *q);
    if (!q) {
        mcf_net_close(s);
        return MCF_QMP_NO_REPLY;
    }
    q->socket = s;
    if (!read_line(q, line, sizeof line, mcf_clock_ms() + GREETING_MS) ||
        !strstr(line, "\"QMP\"") ||
        !mcf_qmp_command(q, "qmp_capabilities", NULL, line, sizeof line)) {
        mcf_qmp_close(q);
        return MCF_QMP_NO_REPLY;
    }
    *out = q;
    return MCF_QMP_OK;
}

void mcf_qmp_close(mcf_qmp *q)
{
    if (q) {
        mcf_net_close(q->socket);
        free(q);
    }
}

int mcf_qmp_command(mcf_qmp *q, const char *command, const char *arguments,
                    char *reply, size_t size)
{
    char message[8192], id[32];
    unsigned number = ++q->next_id;
    int n = snprintf(message, sizeof message, "{\"execute\":\"%s\",\"id\":\"mcf-%u\"%s%s}\n",
                     command, number, arguments ? ",\"arguments\":" : "",
                     arguments ? arguments : "");
    reply[0] = '\0';
    if (n < 0 || (size_t)n >= sizeof message)
        return 0;
    /* Commands are far smaller than the socket's buffer, so they go at once. */
    if (mcf_net_send(q->socket, message, (size_t)n) != n)
        return 0;
    /* Events may arrive first. Only the reply to this command has its id. */
    snprintf(id, sizeof id, "\"id\": \"mcf-%u\"", number);
    int64_t deadline = mcf_clock_ms() + REPLY_MS;
    while (read_line(q, reply, size, deadline))
        if (strstr(reply, id))
            return strstr(reply, "\"error\": {") == NULL;
    return 0;
}

int mcf_json_string(char *out, size_t size, const char *text)
{
    size_t used = 0;
    if (size < 3)
        return 0;
    out[used++] = '"';
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        char escaped[8];
        if (*p == '"' || *p == '\\')
            snprintf(escaped, sizeof escaped, "\\%c", *p);
        else if (*p < 0x20)
            snprintf(escaped, sizeof escaped, "\\u%04x", *p);
        else
            snprintf(escaped, sizeof escaped, "%c", *p);
        size_t n = strlen(escaped);
        if (used + n + 2 > size)
            return 0;
        memcpy(out + used, escaped, n);
        used += n;
    }
    out[used++] = '"';
    out[used] = '\0';
    return 1;
}
