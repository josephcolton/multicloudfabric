/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The program's manifest makes the "A" functions take UTF-8. */
#include "platform/system.h"

#include <windows.h>
#include <bcrypt.h>
#include <winioctl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mcf_absolute_path(char out[MCF_PATH], const char *path)
{
    DWORD n = GetFullPathNameA(path, MCF_PATH, out, NULL);
    if (n == 0 || n >= MCF_PATH)
        return 0;
    for (char *p = out; *p; p++)
        if (*p == '\\')
            *p = '/';
    return 1;
}

int mcf_short_name(char out[40], const char *folder)
{
    static volatile LONG last;
    int number = (int)(InterlockedIncrement(&last) & 0x7fffffff);
    /* Like the "subst" command, but not with a letter, so it is not shown as a disk. */
    snprintf(out, 40, "mcfabric-%lu-%d", GetCurrentProcessId(), number);
    if (!DefineDosDeviceA(DDD_NO_BROADCAST_SYSTEM, out, folder))
        return -1;
    snprintf(out, 40, "//./mcfabric-%lu-%d", GetCurrentProcessId(), number);
    return number;
}

void mcf_end_short_name(int number, const char *folder)
{
    char name[40];
    snprintf(name, sizeof name, "mcfabric-%lu-%d", GetCurrentProcessId(), number);
    DefineDosDeviceA(DDD_NO_BROADCAST_SYSTEM | DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, name, folder);
}

int mcf_program_folder(char out[MCF_PATH])
{
    char path[MCF_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MCF_PATH);
    if (n == 0 || n >= MCF_PATH || !mcf_absolute_path(out, path))
        return 0;
    *strrchr(out, '/') = '\0';
    return 1;
}

int mcf_exists(const char *path)
{
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

int mcf_make_dir(const char *path) { return CreateDirectoryA(path, NULL) != 0; }

int mcf_remove_file(const char *path)
{
    /* A program that has just stopped may hold its files a moment longer. */
    for (int i = 0; i < 50; i++) {
        if (DeleteFileA(path))
            return 1;
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
            return 1;
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED)
            return 0;
        Sleep(100);
    }
    return 0;
}

int mcf_remove_dir(const char *path)
{
    return RemoveDirectoryA(path) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

int mcf_rename(const char *from, const char *to) { return MoveFileExA(from, to, 0) != 0; }
int mcf_replace_file(const char *from, const char *to) { return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }

int mcf_make_read_only(const char *path)
{
    return SetFileAttributesA(path, FILE_ATTRIBUTE_READONLY) != 0;
}

int mcf_make_writable(const char *path)
{
    return SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL) != 0;
}

int mcf_is_read_only(const char *path)
{
    DWORD about = GetFileAttributesA(path);
    return about != INVALID_FILE_ATTRIBUTES && (about & FILE_ATTRIBUTE_READONLY);
}

mcf_file_kind mcf_file_about(const char *path, int64_t *size)
{
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &about))
        return MCF_NO_FILE;
    *size = (int64_t)about.nFileSizeHigh << 32 | about.nFileSizeLow;
    return about.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? MCF_OTHER_FILE
           : about.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? MCF_FOLDER : MCF_FILE;
}

int64_t mcf_file_time(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &about))
        return 0;
    /* Windows counts tenths of microseconds since 1601. */
    const int64_t t = (int64_t)about.ftLastWriteTime.dwHighDateTime << 32 | about.ftLastWriteTime.dwLowDateTime;
    return t / 10000000 - 11644473600;
}

int mcf_seek(FILE *f, int64_t place) { return _fseeki64(f, place, SEEK_SET) == 0; }

int mcf_set_size(FILE *f, int64_t size)
{
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    LARGE_INTEGER end;
    DWORD n;
    end.QuadPart = size;
    /* Not every file system has this. Then all of its space is taken at once. */
    DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &n, NULL);
    return SetFilePointerEx(h, end, NULL, FILE_BEGIN) && SetEndOfFile(h) && mcf_seek(f, 0);
}

int mcf_flush_to_disk(FILE *f) { return fflush(f) == 0 && _commit(_fileno(f)) == 0; }

int mcf_same_path(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n) == 0; }

int mcf_list_dir(const char *path, void (*visit)(const char *, void *), void *context)
{
    char pattern[MCF_PATH];
    WIN32_FIND_DATAA found;
    if (!mcf_path(pattern, "%s/*", path))
        return 0;
    HANDLE h = FindFirstFileA(pattern, &found);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (strcmp(found.cFileName, ".") != 0 && strcmp(found.cFileName, "..") != 0)
            visit(found.cFileName, context);
    } while (FindNextFileA(h, &found));
    FindClose(h);
    return 1;
}

mcf_lock *mcf_lock_take(const char *path)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                           FILE_FLAG_DELETE_ON_CLOSE, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : (mcf_lock *)h;
}

void mcf_lock_release(mcf_lock *lock)
{
    if (lock)
        CloseHandle((HANDLE)lock);
}

int mcf_random(void *data, size_t length)
{
    return BCryptGenRandom(NULL, data, (ULONG)length,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

void mcf_sleep(unsigned milliseconds) { Sleep(milliseconds); }

int64_t mcf_clock_ns(void)
{
    static LARGE_INTEGER rate;
    LARGE_INTEGER now;
    if (!rate.QuadPart)
        QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&now);
    /* In two parts, because the whole product would overflow. */
    return now.QuadPart / rate.QuadPart * 1000000000 +
           now.QuadPart % rate.QuadPart * 1000000000 / rate.QuadPart;
}

int64_t mcf_clock_ms(void) { return mcf_clock_ns() / 1000000; }

void mcf_precise_waits(void)
{
    /* Windows 11 otherwise ignores the request from programs without a window. */
    PROCESS_POWER_THROTTLING_STATE state = {PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                            PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
    timeBeginPeriod(1);
}

int64_t mcf_free_memory(void)
{
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? (int64_t)(m.ullAvailPhys >> 20) : -1;
}

int64_t mcf_free_disk(const char *path)
{
    ULARGE_INTEGER n;
    return GetDiskFreeSpaceExA(path, &n, NULL, NULL) ? (int64_t)(n.QuadPart >> 20) : -1;
}

/* Quotes arguments the way Windows programs split them. */
static char *command_line(const char *const argv[])
{
    size_t size = 1;
    for (int i = 0; argv[i]; i++)
        size += strlen(argv[i]) * 2 + 3;
    char *line = malloc(size), *out = line;
    if (!line)
        return NULL;
    for (int i = 0; argv[i]; i++) {
        if (i)
            *out++ = ' ';
        *out++ = '"';
        size_t slashes = 0;
        for (const char *p = argv[i]; *p; p++) {
            if (*p == '"')
                for (slashes++; slashes > 0; slashes--)
                    *out++ = '\\';
            slashes = *p == '\\' ? slashes + 1 : 0;
            *out++ = *p;
        }
        for (; slashes > 0; slashes--)
            *out++ = '\\';
        *out++ = '"';
    }
    *out = '\0';
    return line;
}

/* Starts a program that inherits only the two handles given. */
static HANDLE start(const char *const argv[], const char *folder, HANDLE input, HANDLE output,
                    DWORD flags)
{
    HANDLE result = NULL, handles[2] = {input, output};
    SIZE_T size = 0;
    STARTUPINFOEXA info;
    PROCESS_INFORMATION process;
    char *line = command_line(argv);
    memset(&info, 0, sizeof info);
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    info.lpAttributeList = malloc(size);
    if (line && info.lpAttributeList &&
        InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) {
        info.StartupInfo.cb = sizeof info;
        info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        info.StartupInfo.hStdInput = input;
        info.StartupInfo.hStdOutput = output;
        info.StartupInfo.hStdError = output;
        if (UpdateProcThreadAttribute(info.lpAttributeList, 0,
                                      PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                      sizeof handles, NULL, NULL) &&
            CreateProcessA(argv[0], line, NULL, NULL, TRUE,
                           flags | EXTENDED_STARTUPINFO_PRESENT, NULL, folder,
                           &info.StartupInfo, &process)) {
            CloseHandle(process.hThread);
            result = process.hProcess;
        }
        DeleteProcThreadAttributeList(info.lpAttributeList);
    }
    free(info.lpAttributeList);
    free(line);
    return result;
}

static HANDLE open_shared(const char *path, DWORD access, DWORD creation)
{
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    return CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                       creation, FILE_ATTRIBUTE_NORMAL, NULL);
}

int mcf_run(const char *const argv[], const char *folder, char *output, size_t size)
{
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE reader, writer, input = open_shared("NUL", GENERIC_READ, OPEN_EXISTING);
    if (!CreatePipe(&reader, &writer, &inherit, 0)) {
        CloseHandle(input);
        return -1;
    }
    HANDLE process = start(argv, folder, input, writer, CREATE_NO_WINDOW);
    CloseHandle(writer);
    CloseHandle(input);
    size_t used = 0;
    char chunk[4096];
    DWORD n, code = (DWORD)-1;
    while (process && ReadFile(reader, chunk, sizeof chunk, &n, NULL) && n > 0) {
        size_t keep = used + n < size ? n : size - 1 - used;
        memcpy(output + used, chunk, keep);
        used += keep;
    }
    output[used] = '\0';
    CloseHandle(reader);
    if (!process)
        return -1;
    WaitForSingleObject(process, INFINITE);
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return (int)code;
}

mcf_process *mcf_spawn(const char *const argv[], const char *folder, const char *log_path)
{
    HANDLE input = open_shared("NUL", GENERIC_READ, OPEN_EXISTING);
    HANDLE log = open_shared(log_path, GENERIC_WRITE, CREATE_ALWAYS);
    HANDLE process = NULL;
    if (input != INVALID_HANDLE_VALUE && log != INVALID_HANDLE_VALUE)
        process = start(argv, folder, input, log,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP);
    if (input != INVALID_HANDLE_VALUE)
        CloseHandle(input);
    if (log != INVALID_HANDLE_VALUE)
        CloseHandle(log);
    return (mcf_process *)process;
}

int mcf_process_running(mcf_process *p)
{
    return WaitForSingleObject((HANDLE)p, 0) == WAIT_TIMEOUT;
}

void mcf_process_kill(mcf_process *p)
{
    TerminateProcess((HANDLE)p, 1);
    WaitForSingleObject((HANDLE)p, 5000);
}

void mcf_process_release(mcf_process *p) { CloseHandle((HANDLE)p); }
