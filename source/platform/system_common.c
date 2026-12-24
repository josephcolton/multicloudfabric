/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/system.h"

#include <ctype.h>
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

int mcf_copy_file(const char *from, const char *to)
{
    char data[16384];
    size_t n;
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    int ok = out != NULL;
    while (ok && (n = fread(data, 1, sizeof data, in)) > 0)
        ok = fwrite(data, 1, n, out) == n;
    ok = ok && !ferror(in);
    if (in)
        fclose(in);
    return (out && fclose(out) != 0) ? 0 : ok;
}

void mcf_read_text(const char *path, char *out, size_t size)
{
    size_t n = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        n = fread(out, 1, size - 1, f);
        fclose(f);
    }
    while (n > 0 && isspace((unsigned char)out[n - 1]))
        n--;
    out[n] = '\0';
}
