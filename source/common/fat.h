/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FAT_H
#define MCF_FAT_H

#include <stdint.h>
#include <stdio.h>

/*
 * Makes and reads the file of a USB drive: one partition with the FAT32 file system,
 * which every system can use. Such a drive has no owners or permissions, and its
 * names are the same in capital and small letters.
 */
enum { MCF_FAT_NAME = 768, MCF_FAT_ITEMS = 100000 };

typedef struct {
    char *path;       /* from the top of the drive, with '/' */
    int parent;       /* number of the folder it is in, which comes before it, or -1 */
    int folder;
    uint32_t size;
    int64_t time;     /* seconds since 1970; only for writing */
    uint32_t cluster; /* where it starts on the drive */
    uint8_t hash[32]; /* of a file, once it was written or copied */
} mcf_fat_item;

typedef struct {
    mcf_fat_item *items;
    int count, room;
} mcf_fat_list;

/* Adds an item with this name inside a parent, and returns it, or NULL without memory. */
mcf_fat_item *mcf_fat_add(mcf_fat_list *list, int parent, const char *name);
void mcf_fat_free(mcf_fat_list *list);
/* Whether a file can have this name on such a drive, and on Windows. */
int mcf_fat_valid_name(const char *name);
/* Compares names as the drive does, for letters without accents. */
int mcf_fat_compare(const char *a, const char *b);

/* How far the copying is. It may be NULL everywhere. */
typedef struct {
    /* The total, in bytes, is 0 while it is not known yet, and -1 while waiting for the copying
     * of another drive. Returning 0 cancels it, if that is possible. */
    int (*step)(void *context, int64_t done, int64_t total);
    void *context;
    int64_t done, total; /* only for the functions that copy */
} mcf_progress;
/* Counts this many bytes more. Returns 0 if it is canceled. */
int mcf_progress_add(mcf_progress *progress, int64_t bytes);

/* Writes a drive with these files from the folder 'from' to an empty file, and fills in their
 * hashes. The functions return NULL, or what went wrong. 'where' is the file it is about, or "". */
const char *mcf_fat_write(FILE *drive, int64_t drive_size, const char *from, mcf_fat_list *list, const char **where,
                          mcf_progress *progress);
extern const char mcf_canceled[]; /* what it returns then */

typedef struct {
    FILE *file;
    uint32_t *table, clusters, cluster_size;
    int64_t data;    /* where the clusters start */
    int in_use;      /* a system has it mounted, or did not unmount it */
    mcf_progress *progress; /* counts what mcf_fat_copy() reads, which cannot be canceled */
} mcf_fat;

/* What is on the drive comes from the VM, so none of it is trusted. */
const char *mcf_fat_open(mcf_fat *fat, FILE *drive);
void mcf_fat_close(mcf_fat *fat); /* but not the file */
const char *mcf_fat_read(mcf_fat *fat, mcf_fat_list *list);
/* Reads a file, for its hash, and copies it to 'out' unless that is NULL. */
const char *mcf_fat_copy(mcf_fat *fat, mcf_fat_item *item, FILE *out);

#endif
