/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_PLATFORM_SYSTEM_H
#define MCF_PLATFORM_SYSTEM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Files, processes and machine information. Paths are UTF-8 and use '/'. */
#define MCF_PATH 1024
/* The most characters in the name of the folder for VMs and networks. Windows allows 259 for a
 * file, and the longest one there is /networks/NETWORK/DEVICE.INTERFACE.sock. */
#ifdef _WIN32
#define MCF_HOME_MAX 147
#else
#define MCF_HOME_MAX 800
#endif

/* Formats a path. Returns 0 if it does not fit. */
int mcf_path(char out[MCF_PATH], const char *format, ...);
int mcf_absolute_path(char out[MCF_PATH], const char *path);

int mcf_exists(const char *path);
int mcf_make_dir(const char *path);  /* fails if it already exists */
int mcf_make_dirs(const char *path); /* succeeds if it already exists */
int mcf_remove_file(const char *path);
int mcf_remove_dir(const char *path); /* only if empty */
int mcf_rename(const char *from, const char *to); /* fails if 'to' exists */
int mcf_replace_file(const char *from, const char *to); /* also if 'to' exists */
int mcf_copy_file(const char *from, const char *to); /* replaces 'to' */
/* Reads the start of a text file, or "" if it cannot be read. */
void mcf_read_text(const char *path, char *out, size_t size);
/* Gives a folder a second, short name in memory, because socket files need one. Returns a number
 * for ending that, or -1. The folder must be written as it was when ending it. */
int mcf_short_name(char out[40], const char *folder);
void mcf_end_short_name(int number, const char *folder);
int mcf_program_folder(char out[MCF_PATH]); /* where this program is */
int mcf_make_read_only(const char *path);
int mcf_make_writable(const char *path);
int mcf_is_read_only(const char *path);
typedef enum { MCF_NO_FILE, MCF_FILE, MCF_FOLDER, MCF_OTHER_FILE /* such as a link */ } mcf_file_kind;
mcf_file_kind mcf_file_about(const char *path, int64_t *size);
int64_t mcf_file_time(const char *path); /* when it was changed, in seconds since 1970, or 0 */
int mcf_seek(FILE *f, int64_t place); /* also beyond 2 GB */
/* Makes an empty file this long. If the disk can do that, it uses space only as it fills. */
int mcf_set_size(FILE *f, int64_t size);
/* Waits until what was written to a file is on the disk. */
int mcf_flush_to_disk(FILE *f);
/* Whether the first n characters of two paths name the same place. */
int mcf_same_path(const char *a, const char *b, size_t n);
/* Calls visit for each name in a folder, except "." and "..". */
int mcf_list_dir(const char *path, void (*visit)(const char *name, void *context),
                 void *context);

/* A lock held by this process, released by the system if it crashes. */
typedef struct mcf_lock mcf_lock;
mcf_lock *mcf_lock_take(const char *path); /* NULL if somebody else holds it */
void mcf_lock_release(mcf_lock *lock);

int mcf_random(void *data, size_t length);
void mcf_sleep(unsigned milliseconds);
int64_t mcf_clock_ms(void);
int64_t mcf_clock_ns(void);
/* Asks for waits that are accurate to about a millisecond. */
void mcf_precise_waits(void);
/* In MB, or -1 if unknown. */
int64_t mcf_free_memory(void);
int64_t mcf_free_disk(const char *path);

/* Runs a program and waits for it. No shell is involved. Collects its output
 * and returns its exit code, or -1 if it could not be started. It starts in
 * the given folder, or in the current one if that is NULL. */
int mcf_run(const char *const argv[], const char *folder, char *output, size_t size);

/* Starts a program that keeps running after this one exits. */
typedef struct mcf_process mcf_process;
mcf_process *mcf_spawn(const char *const argv[], const char *folder, const char *log_path);
int mcf_process_running(mcf_process *p);
void mcf_process_kill(mcf_process *p);
void mcf_process_release(mcf_process *p); /* does not stop the program */

#endif
