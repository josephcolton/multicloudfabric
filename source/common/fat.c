/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common/fat.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "common/sha256.h"
#include "platform/system.h"

enum {
    SECTOR = 512,
    START = 2048,     /* sectors before the partition, as other tools leave */
    RESERVED = 32,    /* sectors before the tables */
    BLOCK = 1 << 18,  /* bytes to copy at once; a cluster is never bigger */
    ENTRY = 32,
    LONG_NAME = 0x0f, FOLDER = 0x10, LABEL = 0x08,
    UNITS = 255,      /* the longest name, in UTF-16 */
    PER_ENTRY = 13,   /* units of a long name in each entry */
    DEEPEST = 64      /* folders inside each other */
};
#define TABLE_END 0x0fffffffu
#define TABLE_MASK 0x0fffffffu
#define CLEAN 0x08000000u /* in the second entry of the table: Windows unmounted it */

static const char NO_MEMORY[] = "there is not enough memory";
static const char DAMAGED[] = "the files on the USB drive are damaged";
static const char CANNOT_READ[] = "the USB drive cannot be read";
static const char CANNOT_WRITE[] = "the USB drive cannot be written. The disk may be full";

const char mcf_canceled[] = "it was canceled";

int mcf_progress_add(mcf_progress *p, int64_t bytes)
{
    if (!p)
        return 1;
    p->done += bytes;
    return !p->step || p->step(p->context, p->done, p->total);
}

static void put16(uint8_t *p, unsigned x) { p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); }
static void put32(uint8_t *p, uint32_t x) { put16(p, x & 0xffff); put16(p + 2, x >> 16); }
static unsigned get16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

/* --- Names --------------------------------------------------------------- */

/* Returns how many UTF-16 units it has, or -1 if it is too long or not right. */
static int to_utf16(const char *text, uint16_t out[UNITS])
{
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        const int more = *p < 0x80 ? 0 : (*p & 0xe0) == 0xc0 ? 1 : (*p & 0xf0) == 0xe0 ? 2 : (*p & 0xf8) == 0xf0 ? 3 : -1;
        static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
        if (more < 0)
            return -1;
        uint32_t c = more ? *p & (0x3fu >> more) : *p;
        p++;
        for (int i = 0; i < more; i++, p++) {
            if ((*p & 0xc0) != 0x80)
                return -1;
            c = c << 6 | (*p & 0x3f);
        }
        if (c < least[more] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000) || n + (c > 0xffff) >= UNITS)
            return -1;
        if (c > 0xffff) {
            c -= 0x10000;
            out[n++] = (uint16_t)(0xd800 | c >> 10);
            c = 0xdc00 | (c & 0x3ff);
        }
        out[n++] = (uint16_t)c;
    }
    return n;
}

static void to_utf8(const uint16_t *in, int count, char out[MCF_FAT_NAME])
{
    char *o = out;
    for (int i = 0; i < count; i++) {
        uint32_t c = in[i];
        if (c >= 0xd800 && c < 0xe000) {
            if (c < 0xdc00 && i + 1 < count && (in[i + 1] & 0xfc00) == 0xdc00)
                c = 0x10000 + ((c & 0x3ff) << 10 | (in[++i] & 0x3ffu));
            else
                c = '_'; /* half of a pair */
        }
        if (c < 0x80) {
            *o++ = (char)c;
        } else if (c < 0x800) {
            *o++ = (char)(0xc0 | c >> 6);
            *o++ = (char)(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            *o++ = (char)(0xe0 | c >> 12);
            *o++ = (char)(0x80 | (c >> 6 & 0x3f));
            *o++ = (char)(0x80 | (c & 0x3f));
        } else {
            *o++ = (char)(0xf0 | c >> 18);
            *o++ = (char)(0x80 | (c >> 12 & 0x3f));
            *o++ = (char)(0x80 | (c >> 6 & 0x3f));
            *o++ = (char)(0x80 | (c & 0x3f));
        }
    }
    *o = '\0';
}

int mcf_fat_compare(const char *a, const char *b)
{
    for (; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {}
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int bad_character(char c) { return (unsigned char)c < 32 || c == 127 || strchr("\"*/:<>?\\|", c) != NULL; }

/* Windows takes these for devices, whatever comes after a dot. */
static int device_name(const char *name)
{
    static const char *const devices[] = {"con", "prn", "aux", "nul", "com", "lpt"};
    char start[8];
    const size_t n = strcspn(name, ". ");
    if (n != 3 && n != 4)
        return 0;
    memcpy(start, name, n);
    start[3] = '\0';
    for (int i = 0; i < 6; i++)
        if (!mcf_fat_compare(start, devices[i]) && (i < 4 ? n == 3 : n == 4 && isdigit((unsigned char)name[3])))
            return 1;
    return 0;
}

int mcf_fat_valid_name(const char *name)
{
    uint16_t units[UNITS];
    const size_t n = strlen(name);
    for (size_t i = 0; i < n; i++)
        if (bad_character(name[i]))
            return 0;
    return n && name[n - 1] != '.' && name[n - 1] != ' ' && name[0] != ' ' && !device_name(name) && to_utf16(name, units) > 0;
}

/* Changes a name from the drive into one that is safe as a file on this computer. */
static void make_valid(char name[MCF_FAT_NAME])
{
    size_t n = strlen(name);
    for (size_t i = 0; i < n; i++)
        if (bad_character(name[i]))
            name[i] = '_';
    if (n && (name[n - 1] == '.' || name[n - 1] == ' '))
        name[n - 1] = '_';
    if (!n || name[0] == ' ' || device_name(name)) {
        if (n > MCF_FAT_NAME - 2)
            n = MCF_FAT_NAME - 2;
        memmove(name + 1, name, n);
        name[0] = '_';
        name[n + 1] = '\0';
    }
}

/* --- Lists --------------------------------------------------------------- */

mcf_fat_item *mcf_fat_add(mcf_fat_list *list, int parent, const char *name)
{
    if (list->count == list->room) {
        const int room = list->room ? list->room * 2 : 64;
        mcf_fat_item *more = realloc(list->items, (size_t)room * sizeof *more);
        if (!more)
            return NULL;
        list->items = more;
        list->room = room;
    }
    const char *above = parent < 0 ? "" : list->items[parent].path;
    const size_t size = strlen(above) + strlen(name) + 2;
    mcf_fat_item *x = &list->items[list->count];
    memset(x, 0, sizeof *x);
    x->path = malloc(size);
    if (!x->path)
        return NULL;
    snprintf(x->path, size, "%s%s%s", above, *above ? "/" : "", name);
    x->parent = parent;
    list->count++;
    return x;
}

void mcf_fat_free(mcf_fat_list *list)
{
    for (int i = 0; i < list->count; i++)
        free(list->items[i].path);
    free(list->items);
    memset(list, 0, sizeof *list);
}

static const char *last_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* --- Writing ------------------------------------------------------------- */

static int write_at(FILE *f, int64_t place, const void *data, size_t n)
{
    return mcf_seek(f, place) && fwrite(data, 1, n, f) == n;
}

/* The date and time as FAT keeps them, which cannot be before 1980. */
static void dos_time(int64_t t, uint8_t *time, uint8_t *date)
{
    if (t < 315532800)
        t = 315532800;
    if (t > 4354819198)
        t = 4354819198;
    const int64_t days = t / 86400, z = days + 719468, era = z / 146097, d = z - era * 146097;
    const int64_t y = (d - d / 1460 + d / 36524 - d / 146096) / 365, in_year = d - (365 * y + y / 4 - y / 100);
    const int64_t m = (5 * in_year + 2) / 153, day = in_year - (153 * m + 2) / 5 + 1, month = m < 10 ? m + 3 : m - 9;
    const int64_t year = y + era * 400 + (month <= 2), s = t % 86400;
    put16(time, (unsigned)(s / 3600 << 11 | s / 60 % 60 << 5 | s % 60 / 2));
    put16(date, (unsigned)((year - 1980) << 9 | month << 5 | day));
}

static uint8_t checksum(const uint8_t name[11])
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++)
        sum = (uint8_t)((sum >> 1 | sum << 7) + name[i]);
    return sum;
}

static void short_entry(uint8_t *p, const char name[11], int attributes, uint32_t cluster, uint32_t size, int64_t time)
{
    memset(p, 0, ENTRY);
    memcpy(p, name, 11);
    p[11] = (uint8_t)attributes;
    dos_time(time, p + 14, p + 16);
    dos_time(time, p + 22, p + 24);
    memcpy(p + 18, p + 24, 2);
    put16(p + 20, cluster >> 16);
    put16(p + 26, cluster & 0xffff);
    put32(p + 28, size);
}

static const uint8_t unit_places[PER_ENTRY] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

static int entries_for(const char *name)
{
    uint16_t units[UNITS];
    return 1 + (to_utf16(name, units) + PER_ENTRY - 1) / PER_ENTRY;
}

/* Every item gets its real name as a long one. The short one is only a number in its folder. */
static uint8_t *write_entries(uint8_t *p, const mcf_fat_item *x, unsigned number)
{
    uint16_t units[UNITS];
    char alias[16];
    const int n = to_utf16(last_name(x->path), units), parts = (n + PER_ENTRY - 1) / PER_ENTRY;
    snprintf(alias, sizeof alias, "MC~%05X%s", number & 0xfffff, "   ");
    const uint8_t sum = checksum((const uint8_t *)alias);
    for (int part = parts; part > 0; part--, p += ENTRY) {
        memset(p, 0, ENTRY);
        p[0] = (uint8_t)(part | (part == parts ? 0x40 : 0));
        p[11] = LONG_NAME;
        p[13] = sum;
        for (int i = 0; i < PER_ENTRY; i++) {
            const int at = (part - 1) * PER_ENTRY + i;
            put16(p + unit_places[i], at < n ? units[at] : at == n ? 0 : 0xffff);
        }
    }
    short_entry(p, alias, x->folder ? FOLDER : 0x20, x->cluster, x->folder ? 0 : x->size, x->time);
    return p + ENTRY;
}

typedef struct { int64_t size; uint8_t *data, *end; unsigned count; } content; /* of a folder */

static const char *write_file(FILE *drive, int64_t place, const char *from, mcf_fat_item *x, uint8_t *data,
                              mcf_progress *progress)
{
    char path[MCF_PATH];
    mcf_sha256_state sum;
    uint64_t total = 0;
    size_t n;
    FILE *in = mcf_path(path, "%s/%s", from, x->path) ? fopen(path, "rb") : NULL;
    if (!in)
        return "a file cannot be read. Another program may be using it";
    const char *problem = mcf_seek(drive, place) ? NULL : CANNOT_WRITE;
    mcf_sha256_begin(&sum);
    while (!problem && (n = fread(data, 1, BLOCK, in)) > 0) {
        total += n;
        if (total > x->size)
            break;
        mcf_sha256_add(&sum, data, n);
        if (fwrite(data, 1, n, drive) != n)
            problem = CANNOT_WRITE;
        else if (!mcf_progress_add(progress, (int64_t)n))
            problem = mcf_canceled;
    }
    if (!problem && ferror(in))
        problem = "a file cannot be read";
    if (!problem && total != x->size)
        problem = "a file was being changed at the same time. Try again";
    fclose(in);
    mcf_sha256_end(&sum, x->hash);
    return problem;
}

const char *mcf_fat_write(FILE *drive, int64_t drive_size, const char *from, mcf_fat_list *list, const char **where,
                          mcf_progress *progress)
{
    const int64_t sectors = drive_size / SECTOR - START;
    const unsigned per_cluster = drive_size <= (int64_t)8 << 30 ? 8 : drive_size <= (int64_t)16 << 30 ? 16 :
                                 drive_size <= (int64_t)32 << 30 ? 32 : 64;
    const uint32_t cluster = per_cluster * SECTOR;
    /* Each entry of a table takes 4 bytes. This is up to a few sectors too many. */
    const uint32_t table_sectors = (uint32_t)((sectors - RESERVED) / (per_cluster * (SECTOR / 4)) + 2);
    const uint32_t clusters = (uint32_t)((sectors - RESERVED - 2 * (int64_t)table_sectors) / per_cluster);
    const int64_t base = (int64_t)START * SECTOR, tables = base + RESERVED * SECTOR,
                  first = tables + 2 * (int64_t)table_sectors * SECTOR;
    uint32_t next = 2;
    uint8_t s[SECTOR], random[4];
    *where = "";
    if (sectors < 1 << 19 || sectors > 0xffffffffu)
        return "a USB drive cannot have that size";

    /* The last one is the top folder. */
    content *folders = calloc((size_t)list->count + 1, sizeof *folders);
    uint8_t *data = malloc(BLOCK);
    uint32_t *table = NULL;
    const char *problem = folders && data ? NULL : NO_MEMORY;
    if (!problem) {
        folders[list->count].size = ENTRY; /* the drive's label */
        for (int i = 0; i < list->count; i++) {
            const mcf_fat_item *x = &list->items[i];
            folders[x->parent < 0 ? list->count : x->parent].size += ENTRY * entries_for(last_name(x->path));
            if (x->folder)
                folders[i].size += 2 * ENTRY; /* itself and the one above it */
        }
    }

    /* Everything is in one piece, in this order: top folder, then all items. */
    uint32_t *lengths = problem ? NULL : calloc((size_t)list->count + 1, sizeof *lengths);
    for (int i = -1; lengths && i < list->count; i++) {
        mcf_fat_item *x = i < 0 ? NULL : &list->items[i];
        content *c = &folders[i < 0 ? list->count : i];
        const int64_t size = !x || x->folder ? c->size : x->size;
        const uint32_t n = (uint32_t)((size + cluster - 1) / cluster);
        if ((!x || x->folder) && size > 65536 * ENTRY) {
            problem = "a folder has too many files for a USB drive";
            *where = x ? x->path : "";
            break;
        }
        if (n > clusters + 2 - next) {
            problem = "the files do not fit on the USB drive";
            break;
        }
        lengths[i + 1] = n;
        if (x)
            x->cluster = n ? next : 0;
        next += n;
        if (!x || x->folder) {
            c->data = calloc(n, cluster);
            if (!c->data) {
                problem = NO_MEMORY;
                break;
            }
            c->end = c->data;
        }
    }
    if (!problem && !lengths)
        problem = NO_MEMORY;
    const size_t table_size = ((size_t)next * 4 + SECTOR - 1) / SECTOR * SECTOR;
    if (!problem && !(table = calloc(1, table_size)))
        problem = NO_MEMORY;

    if (!problem) {
        uint8_t *t = (uint8_t *)table;
        put32(t, 0x0ffffff8);
        put32(t + 4, TABLE_END);
        uint32_t at = 2;
        for (int i = 0; i <= list->count; i++)
            for (uint32_t n = lengths[i]; n; n--, at++)
                put32(t + 4 * (size_t)at, n == 1 ? TABLE_END : at + 1);

        content *top = &folders[list->count];
        short_entry(top->end, "MCFABRIC   ", LABEL, 0, 0, 0);
        top->end += ENTRY;
        for (int i = 0; i < list->count; i++) {
            const mcf_fat_item *x = &list->items[i];
            content *above = x->parent < 0 ? top : &folders[x->parent];
            if (x->folder) {
                const uint32_t up = x->parent < 0 ? 0 : list->items[x->parent].cluster;
                short_entry(folders[i].end, ".          ", FOLDER, x->cluster, 0, x->time);
                short_entry(folders[i].end + ENTRY, "..         ", FOLDER, up, 0, x->time);
                folders[i].end += 2 * ENTRY;
            }
            above->end = write_entries(above->end, x, ++above->count);
        }
        if (!mcf_set_size(drive, drive_size))
            problem = CANNOT_WRITE;
    }
#define PLACE(c) (first + (int64_t)((c) - 2) * cluster)
    if (!problem && !write_at(drive, PLACE(2), folders[list->count].data, (size_t)lengths[0] * cluster))
        problem = CANNOT_WRITE;
    for (int i = 0; !problem && i < list->count; i++) {
        mcf_fat_item *x = &list->items[i];
        *where = x->path;
        if (x->folder)
            problem = write_at(drive, PLACE(x->cluster), folders[i].data, (size_t)lengths[i + 1] * cluster) ? NULL : CANNOT_WRITE;
        else
            problem = write_file(drive, x->size ? PLACE(x->cluster) : 0, from, x, data, progress);
    }
#undef PLACE
    if (!problem) {
        *where = "";
        int ok = write_at(drive, tables, table, table_size) &&
                 write_at(drive, tables + (int64_t)table_sectors * SECTOR, table, table_size) && mcf_random(random, sizeof random);

        memset(s, 0, sizeof s); /* how much is free */
        put32(s, 0x41615252);
        put32(s + 484, 0x61417272);
        put32(s + 488, clusters + 2 - next);
        put32(s + 492, next);
        put32(s + 508, 0xaa550000);
        ok = ok && write_at(drive, base + SECTOR, s, sizeof s) && write_at(drive, base + 7 * SECTOR, s, sizeof s);

        memset(s, 0, sizeof s); /* the first sector of the partition */
        memcpy(s, "\xeb\x58\x90MSWIN4.1", 11);
        put16(s + 11, SECTOR);
        s[13] = (uint8_t)per_cluster;
        put16(s + 14, RESERVED);
        s[16] = 2; /* tables */
        s[21] = 0xf8;
        put16(s + 24, 63);
        put16(s + 26, 255);
        put32(s + 28, START);
        put32(s + 32, (uint32_t)sectors);
        put32(s + 36, table_sectors);
        put32(s + 44, 2); /* cluster of the top folder */
        put16(s + 48, 1);
        put16(s + 50, 6);
        s[64] = 0x80;
        s[66] = 0x29;
        memcpy(s + 67, random, 4);
        memcpy(s + 71, "MCFABRIC   FAT32   ", 19);
        put16(s + 510, 0xaa55);
        ok = ok && write_at(drive, base, s, sizeof s) && write_at(drive, base + 6 * SECTOR, s, sizeof s);

        memset(s, 0, sizeof s); /* the partition table */
        memcpy(s + 440, random, 4);
        memcpy(s + 447, "\xfe\xff\xff\x0c\xfe\xff\xff", 7);
        put32(s + 454, START);
        put32(s + 458, (uint32_t)sectors);
        put16(s + 510, 0xaa55);
        ok = ok && write_at(drive, 0, s, sizeof s);
        if (!ok || fflush(drive) != 0)
            problem = CANNOT_WRITE;
    }
    for (int i = 0; folders && i <= list->count; i++)
        free(folders[i].data);
    free(folders);
    free(lengths);
    free(table);
    free(data);
    return problem;
}

/* --- Reading ------------------------------------------------------------- */

static int read_at(FILE *f, int64_t place, void *data, size_t n) { return mcf_seek(f, place) && fread(data, 1, n, f) == n; }

static int is_fat32(const uint8_t s[SECTOR]) { return get16(s + 510) == 0xaa55 && !memcmp(s + 82, "FAT32   ", 8); }

const char *mcf_fat_open(mcf_fat *fat, FILE *drive)
{
    static const char other[] = "the USB drive was formatted in the virtual machine in a way that MCFabric cannot read";
    uint8_t s[SECTOR];
    int64_t base = 0;
    memset(fat, 0, sizeof *fat);
    fat->file = drive;
    if (!read_at(drive, 0, s, sizeof s))
        return CANNOT_READ;
    if (!is_fat32(s)) { /* else it has no partitions */
        base = (int64_t)get32(s + 454) * SECTOR;
        if (get16(s + 510) != 0xaa55 || !base || !read_at(drive, base, s, sizeof s) || !is_fat32(s))
            return other;
    }
    const uint32_t per_cluster = s[13], reserved = get16(s + 14), tables = s[16], sectors = get32(s + 32), length = get32(s + 36);
    if (get16(s + 11) != SECTOR || !per_cluster || (per_cluster & (per_cluster - 1)) || !tables || tables > 4 || !length ||
        (uint64_t)reserved + (uint64_t)tables * length >= sectors)
        return other;
    fat->cluster_size = per_cluster * SECTOR;
    fat->data = base + (int64_t)((uint64_t)reserved + (uint64_t)tables * length) * SECTOR;
    fat->clusters = (uint32_t)((sectors - reserved - (uint64_t)tables * length) / per_cluster);
    if (length < 0x2000000 && fat->clusters + 2 > length * (SECTOR / 4))
        fat->clusters = length * (SECTOR / 4) - 2;
    if (fat->clusters > 0x4000000) /* bigger than any drive made here */
        return other;
    const size_t size = ((size_t)fat->clusters + 2) * 4;
    fat->table = malloc(size + 4); /* and the number of the top folder's cluster */
    if (!fat->table)
        return NO_MEMORY;
    if (!read_at(drive, base + (int64_t)reserved * SECTOR, fat->table, size)) {
        mcf_fat_close(fat);
        return CANNOT_READ;
    }
    for (uint32_t i = 0; i < fat->clusters + 2; i++)
        fat->table[i] = get32((uint8_t *)&fat->table[i]);
    fat->table[fat->clusters + 2] = get32(s + 44);
    fat->in_use = (s[65] & 1) || !(fat->table[1] & CLEAN);
    return NULL;
}

void mcf_fat_close(mcf_fat *fat)
{
    free(fat->table);
    fat->table = NULL;
}

static int real_cluster(const mcf_fat *fat, uint32_t c) { return c >= 2 && c < fat->clusters + 2; }

static int read_cluster(const mcf_fat *fat, uint32_t c, void *data, size_t n)
{
    return read_at(fat->file, fat->data + (int64_t)(c - 2) * fat->cluster_size, data, n);
}

/* Reads everything in a folder. Returns NULL if that is not possible. */
static uint8_t *read_folder(const mcf_fat *fat, uint32_t cluster, size_t *size)
{
    enum { MOST = 65536 * ENTRY };
    uint8_t *data = NULL;
    *size = 0;
    while (real_cluster(fat, cluster) && *size + fat->cluster_size <= MOST) {
        uint8_t *more = realloc(data, *size + fat->cluster_size);
        if (!more || !read_cluster(fat, cluster, more + *size, fat->cluster_size)) {
            free(more ? more : data);
            return NULL;
        }
        data = more;
        *size += fat->cluster_size;
        cluster = fat->table[cluster] & TABLE_MASK;
    }
    if (cluster < TABLE_END - 7) { /* it does not end, or not properly */
        free(data);
        return NULL;
    }
    return data;
}

static void short_name(const uint8_t *p, char out[MCF_FAT_NAME])
{
    int n = 0;
    for (int i = 0; i < 11; i++) {
        if (i == 8 && p[8] != ' ')
            out[n++] = '.';
        if (p[i] == ' ')
            continue;
        const int small = p[12] & (i < 8 ? 0x08 : 0x10), c = i || p[0] != 5 ? p[i] : 0xe5;
        out[n++] = (char)(c > 126 ? '_' : small ? tolower(c) : c);
    }
    out[n] = '\0';
}

static const char *read_entries(const uint8_t *data, size_t size, int parent, mcf_fat_list *list)
{
    uint16_t units[20 * PER_ENTRY];
    char name[MCF_FAT_NAME + 4];
    int expected = 0, count = 0;
    uint8_t sum = 0;
    for (const uint8_t *p = data; p < data + size && *p; p += ENTRY) {
        if (*p == 0xe5) { /* deleted */
            count = expected = 0;
            continue;
        }
        if (p[11] == LONG_NAME) { /* the parts come before the entry, last one first */
            const int part = *p & 0x1f;
            if (*p & 0x40) {
                expected = part <= 20 ? part : 0;
                count = 0;
                sum = p[13];
            }
            if (!part || part != expected || p[13] != sum) {
                expected = count = 0;
                continue;
            }
            for (int i = PER_ENTRY - 1; i >= 0; i--) {
                const unsigned c = get16(p + unit_places[i]);
                units[(part - 1) * PER_ENTRY + i] = (uint16_t)c;
                if (!c)
                    count = (part - 1) * PER_ENTRY + i;
                else if (!count && c != 0xffff)
                    count = (part - 1) * PER_ENTRY + i + 1;
            }
            expected--;
            if (!expected && !count)
                expected = -1;
            continue;
        }
        const int is_long = count && !expected && sum == checksum(p);
        const int named = p[11] & LABEL || !memcmp(p, ".          ", 11) || !memcmp(p, "..         ", 11);
        if (!named) {
            if (is_long)
                to_utf8(units, count > UNITS ? UNITS : count, name);
            else
                short_name(p, name);
            make_valid(name);
            if (list->count >= MCF_FAT_ITEMS)
                return "there are too many files on the USB drive";
            mcf_fat_item *x = mcf_fat_add(list, parent, name);
            if (!x)
                return NO_MEMORY;
            x->folder = (p[11] & FOLDER) != 0;
            x->size = x->folder ? 0 : get32(p + 28);
            x->cluster = (get16(p + 20) & 0x0fff) << 16 | get16(p + 26);
        }
        count = expected = 0;
    }
    return NULL;
}

const char *mcf_fat_read(mcf_fat *fat, mcf_fat_list *list)
{
    uint64_t total = 0;
    for (int i = -1; i < list->count; i++) {
        if (i >= 0 && !list->items[i].folder) {
            total += list->items[i].size;
            continue;
        }
        int depth = 0;
        for (int above = i; above >= 0; above = list->items[above].parent)
            depth++;
        size_t size;
        uint8_t *data = depth > DEEPEST ? NULL :
                        read_folder(fat, i < 0 ? fat->table[fat->clusters + 2] : list->items[i].cluster, &size);
        if (!data)
            return DAMAGED;
        const char *problem = read_entries(data, size, i, list);
        free(data);
        if (problem)
            return problem;
    }
    /* Else files that share clusters could fill the disk of this computer. */
    return total > (uint64_t)fat->clusters * fat->cluster_size ? DAMAGED : NULL;
}

const char *mcf_fat_copy(mcf_fat *fat, mcf_fat_item *x, FILE *out)
{
    uint8_t *data = malloc(BLOCK);
    mcf_sha256_state sum;
    const char *problem = data ? NULL : NO_MEMORY;
    uint32_t c = x->cluster, left = x->size;
    mcf_sha256_begin(&sum);
    while (!problem && left) {
        if (!real_cluster(fat, c)) {
            problem = DAMAGED;
            break;
        }
        /* As many clusters as are beside each other. */
        const uint32_t start = c;
        size_t n = 0;
        do {
            n += fat->cluster_size;
            c = fat->table[c] & TABLE_MASK;
        } while (n < left && n + fat->cluster_size <= BLOCK && c == start + n / fat->cluster_size && real_cluster(fat, c));
        if (n > left)
            n = left;
        if (!read_cluster(fat, start, data, n))
            problem = CANNOT_READ;
        else if (out && fwrite(data, 1, n, out) != n)
            problem = "a file cannot be written. The disk may be full";
        mcf_sha256_add(&sum, data, n);
        left -= (uint32_t)n;
        mcf_progress_add(fat->progress, (int64_t)n);
    }
    mcf_sha256_end(&sum, x->hash);
    free(data);
    return problem;
}
