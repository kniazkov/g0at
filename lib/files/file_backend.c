/** @file file_backend.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Ordinary binary files backed by synchronous OS handles.
 */
#ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#endif
#include "file_backend.h"

#include "file_system_internal.h"
#include "lib/memory/allocate.h"

#include <string.h>
#ifdef _WIN32
#    include <windows.h>
typedef HANDLE native_file_t;
#    define BAD_FILE INVALID_HANDLE_VALUE

static native_file_t open_native(const char *path, unsigned flags) {
    DWORD access = flags & FILE_OPEN_READ ? GENERIC_READ : 0;
    if (flags & FILE_OPEN_APPEND)
        access |= FILE_APPEND_DATA;
    else if (flags & FILE_OPEN_WRITE)
        access |= GENERIC_WRITE;
    DWORD disposition = OPEN_EXISTING;
    if (flags & FILE_OPEN_EXCLUSIVE)
        disposition = CREATE_NEW;
    else if (flags & FILE_OPEN_TRUNCATE)
        disposition = flags & FILE_OPEN_CREATE ? CREATE_ALWAYS : TRUNCATE_EXISTING;
    else if (flags & FILE_OPEN_CREATE)
        disposition = OPEN_ALWAYS;
    wchar_t *wide = fs_wide(path);
    if (!wide)
        return BAD_FILE;
    HANDLE h = CreateFileW(wide,
                           access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL,
                           disposition,
                           FILE_ATTRIBUTE_NORMAL,
                           NULL);
    DWORD code = GetLastError();
    FREE(wide);
    SetLastError(code);
    return h;
}
#else
#    include <errno.h>
#    include <fcntl.h>
#    include <limits.h>
#    include <unistd.h>
typedef int native_file_t;
#    define BAD_FILE (-1)

static native_file_t open_native(const char *path, unsigned flags) {
    int mode = O_RDONLY;
    if (flags & FILE_OPEN_WRITE)
        mode = flags & FILE_OPEN_READ ? O_RDWR : O_WRONLY;
    if (flags & FILE_OPEN_CREATE)
        mode |= O_CREAT;
    if (flags & FILE_OPEN_EXCLUSIVE)
        mode |= O_EXCL;
    if (flags & FILE_OPEN_TRUNCATE)
        mode |= O_TRUNC;
    if (flags & FILE_OPEN_APPEND)
        mode |= O_APPEND;
    int fd;
    do {
        fd = open(path, mode | O_CLOEXEC, 0666);
    } while (fd < 0 && errno == EINTR);
    return fd;
}
#endif

struct file_backend_t {
    native_file_t handle;
    char path[];
};

file_backend_t *open_file_backend(const char *path, unsigned flags, fs_error_t *error) {
    if (!fs_valid(path, error))
        return NULL;
    native_file_t handle = open_native(path, flags);
    if (handle == BAD_FILE) {
        fs_native_error(error, "open", path);
        return NULL;
    }
    file_backend_t *file = ALLOC(sizeof(*file) + strlen(path) + 1);
    file->handle = handle;
    strcpy(file->path, path);
    return file;
}

bool read_file_backend(file_backend_t *file,
                       void *data,
                       size_t size,
                       size_t *used,
                       fs_error_t *error) {
    *used = 0;
#ifdef _WIN32
    DWORD n;
    if (!ReadFile(file->handle, data, size > MAXDWORD ? MAXDWORD : (DWORD)size, &n, NULL))
        return fs_native_error(error, "read", file->path);
#else
    ssize_t n;
    do {
        n = read(file->handle, data, size > SSIZE_MAX ? SSIZE_MAX : size);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return fs_native_error(error, "read", file->path);
#endif
    *used = (size_t)n;
    return true;
}

bool write_file_backend(file_backend_t *file,
                        const void *data,
                        size_t size,
                        size_t *used,
                        fs_error_t *error) {
    *used = 0;
#ifdef _WIN32
    DWORD n;
    if (!WriteFile(file->handle, data, size > MAXDWORD ? MAXDWORD : (DWORD)size, &n, NULL))
        return fs_native_error(error, "write", file->path);
#else
    ssize_t n;
    do {
        n = write(file->handle, data, size > SSIZE_MAX ? SSIZE_MAX : size);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return fs_native_error(error, "write", file->path);
#endif
    *used = (size_t)n;
    return true;
}

bool flush_file_backend(file_backend_t *file, fs_error_t *error) {
    /* Successful transfers already reached the kernel. */
    return true;
}

bool close_file_backend(file_backend_t **owner, fs_error_t *error) {
    file_backend_t *file = *owner;
    if (!file)
        return true;
    *owner = NULL;
#ifdef _WIN32
    bool ok = CloseHandle(file->handle) != 0;
#else
    bool ok = close(file->handle) == 0;
#endif
    if (!ok)
        fs_native_error(error, "close", file->path);
    FREE(file);
    return ok;
}
