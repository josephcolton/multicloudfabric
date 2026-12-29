/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE
#include "platform/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int mcf_absolute_path(char out[MCF_PATH], const char *path)
{
    char here[MCF_PATH];
    if (path[0] == '/')
        return mcf_path(out, "%s", path);
    return getcwd(here, sizeof here) && mcf_path(out, "%s/%s", here, path);
}

int mcf_short_name(char out[40], const char *folder)
{
    int fd = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    snprintf(out, 40, "/proc/self/fd/%d", fd);
    return fd;
}

void mcf_end_short_name(int number, const char *folder)
{
    (void)folder;
    close(number);
}

int mcf_program_folder(char out[MCF_PATH])
{
    ssize_t n = readlink("/proc/self/exe", out, MCF_PATH - 1);
    if (n <= 0)
        return 0;
    out[n] = '\0';
    *strrchr(out, '/') = '\0';
    return 1;
}

int mcf_exists(const char *path) { return access(path, F_OK) == 0; }
int mcf_make_dir(const char *path) { return mkdir(path, 0700) == 0; }
int mcf_remove_file(const char *path) { return unlink(path) == 0 || errno == ENOENT; }
int mcf_remove_dir(const char *path) { return rmdir(path) == 0 || errno == ENOENT; }
int mcf_make_read_only(const char *path) { return chmod(path, 0444) == 0; }

int mcf_make_writable(const char *path) { return chmod(path, 0644) == 0; }
int mcf_is_read_only(const char *path)
{
    struct stat about;
    return stat(path, &about) == 0 && !(about.st_mode & 0200);
}

mcf_file_kind mcf_file_about(const char *path, int64_t *size)
{
    struct stat about;
    if (lstat(path, &about) != 0)
        return MCF_NO_FILE;
    *size = about.st_size;
    return S_ISREG(about.st_mode) ? MCF_FILE : S_ISDIR(about.st_mode) ? MCF_FOLDER : MCF_OTHER_FILE;
}

int64_t mcf_file_time(const char *path)
{
    struct stat about;
    return stat(path, &about) == 0 ? (int64_t)about.st_mtime : 0;
}

int mcf_seek(FILE *f, int64_t place) { return fseeko(f, (off_t)place, SEEK_SET) == 0; }
int mcf_set_size(FILE *f, int64_t size) { return ftruncate(fileno(f), (off_t)size) == 0; }

int mcf_flush_to_disk(FILE *f) { return fflush(f) == 0 && fsync(fileno(f)) == 0; }

int mcf_same_path(const char *a, const char *b, size_t n) { return strncmp(a, b, n) == 0; }

int mcf_rename(const char *from, const char *to)
{
    return link(from, to) == 0 && unlink(from) == 0;
}

int mcf_replace_file(const char *from, const char *to) { return rename(from, to) == 0; }

int mcf_list_dir(const char *path, void (*visit)(const char *, void *), void *context)
{
    DIR *d = opendir(path);
    if (!d)
        return 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;)
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            visit(e->d_name, context);
    closedir(d);
    return 1;
}

struct mcf_lock { int fd; };

mcf_lock *mcf_lock_take(const char *path)
{
    mcf_lock *lock = malloc(sizeof *lock);
    if (!lock)
        return NULL;
    lock->fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock->fd < 0 || flock(lock->fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock->fd >= 0)
            close(lock->fd);
        free(lock);
        return NULL;
    }
    return lock;
}

void mcf_lock_release(mcf_lock *lock)
{
    if (lock) {
        close(lock->fd);
        free(lock);
    }
}

int mcf_random(void *data, size_t length)
{
    FILE *f = fopen("/dev/urandom", "rb");
    int ok = f && fread(data, 1, length, f) == length;
    if (f)
        fclose(f);
    return ok;
}

void mcf_sleep(unsigned milliseconds)
{
    struct timespec t = {(time_t)(milliseconds / 1000), (long)(milliseconds % 1000) * 1000000};
    nanosleep(&t, NULL);
}

int64_t mcf_clock_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int64_t mcf_clock_ms(void) { return mcf_clock_ns() / 1000000; }

void mcf_precise_waits(void) {} /* Linux needs nothing for this */

int64_t mcf_free_memory(void)
{
    char line[256];
    long long kb = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && kb < 0 && fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %lld kB", &kb) != 1)
            kb = -1;
    if (f)
        fclose(f);
    return kb < 0 ? -1 : kb / 1024;
}

int64_t mcf_free_disk(const char *path)
{
    struct statvfs s;
    if (statvfs(path, &s) != 0)
        return -1;
    return (int64_t)(s.f_bavail * s.f_frsize >> 20);
}

struct mcf_process { pid_t pid; int done; };

static pid_t start(const char *const argv[], const char *folder, int output, int detach)
{
    pid_t pid = fork();
    if (pid == 0) {
        int input = open("/dev/null", O_RDONLY);
        if (folder && chdir(folder) != 0)
            _exit(127);
        if (detach)
            setsid();
        dup2(input, 0);
        dup2(output, 1);
        dup2(output, 2);
        for (int fd = 3; fd < 256; fd++)
            close(fd);
        execv(argv[0], (char *const *)(uintptr_t)argv);
        _exit(127);
    }
    return pid;
}

int mcf_run(const char *const argv[], const char *folder, char *output, size_t size)
{
    int ends[2], status;
    if (pipe(ends) != 0)
        return -1;
    pid_t pid = start(argv, folder, ends[1], 0);
    close(ends[1]);
    size_t used = 0;
    char chunk[4096];
    for (;;) {
        ssize_t n = pid < 0 ? 0 : read(ends[0], chunk, sizeof chunk);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        size_t keep = used + (size_t)n < size ? (size_t)n : size - 1 - used;
        memcpy(output + used, chunk, keep);
        used += keep;
    }
    output[used] = '\0';
    close(ends[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
        WEXITSTATUS(status) == 127)
        return -1;
    return WEXITSTATUS(status);
}

mcf_process *mcf_spawn(const char *const argv[], const char *folder, const char *log_path)
{
    int log = open(log_path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    mcf_process *p = calloc(1, sizeof *p);
    if (log >= 0 && p)
        p->pid = start(argv, folder, log, 1);
    if (log >= 0)
        close(log);
    if (p && p->pid <= 0) {
        free(p);
        p = NULL;
    }
    return p;
}

int mcf_process_running(mcf_process *p)
{
    if (!p->done && waitpid(p->pid, NULL, WNOHANG) == p->pid)
        p->done = 1;
    return !p->done;
}

void mcf_process_kill(mcf_process *p)
{
    if (mcf_process_running(p)) {
        kill(p->pid, SIGKILL);
        waitpid(p->pid, NULL, 0);
        p->done = 1;
    }
}

void mcf_process_release(mcf_process *p) { free(p); }
