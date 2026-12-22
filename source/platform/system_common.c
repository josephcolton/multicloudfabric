/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/system.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

int mcf_path(char out[MCF_PATH], const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out, MCF_PATH, format, args);
    va_end(args);
    if (n < 0 || n >= MCF_PATH) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

int mcf_make_dirs(const char *path)
{
    char part[MCF_PATH];
    if (!mcf_path(part, "%s", path))
        return 0;
    for (char *p = part + 1; *p; p++) {
        if (*p == '/' && p[-1] != ':' && p[-1] != '/') {
            *p = '\0';
            if (!mcf_exists(part) && !mcf_make_dir(part) && !mcf_exists(part))
                return 0;
            *p = '/';
        }
    }
    return mcf_exists(part) || mcf_make_dir(part) || mcf_exists(part);
}
