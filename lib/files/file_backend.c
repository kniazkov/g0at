/** @file file_backend.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Ordinary binary files backed by synchronous OS handles.
 */
#define _FILE_OFFSET_BITS 64
#ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#endif
#include "file_backend.h"

#include "console_io.h"
#include "file_system_internal.h"
#include "lib/memory/allocate.h"
#include "lib/platform/windows_target.h"

#include <errno.h>
#include <string.h>
#ifdef _WIN32
#    include <io.h>
#    include <windows.h>
typedef HANDLE native_file_t;
#    define BAD_FILE INVALID_HANDLE_VALUE

static native_file_t open_native(const char *path, unsigned flags) {
    DWORD access = flags & FILE_OPEN_READ ? GENERIC_READ : 0;
    if (flags & FILE_OPEN_APPEND)
        access |= FILE_APPEND_DATA | FILE_READ_ATTRIBUTES;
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
#    include <fcntl.h>
#    include <limits.h>
#    include <sys/stat.h>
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
#ifdef _WIN32
    bool shared_standard_disk;
#endif
    char path[];
};

#ifdef _WIN32
/* Duplicated host descriptors can refer to one file object, even across
   stdout/stderr aliases. Its disk cursor is shared across all VM owners.
   Avoid this lock entirely for pipes, consoles and privately opened files. */
static SRWLOCK standard_disk_cursor = SRWLOCK_INIT;

#    ifdef GOAT_TEST_STANDARD_DISK_CURSOR
/* Only the dedicated test object has this observation point. */
void observe_standard_disk_cursor(SRWLOCK *lock, bool acquired);
#    endif

static void lock_standard_disk(file_backend_t *file) {
    if (!file->shared_standard_disk)
        return;
#    ifdef GOAT_TEST_STANDARD_DISK_CURSOR
    observe_standard_disk_cursor(&standard_disk_cursor, false);
#    endif
    AcquireSRWLockExclusive(&standard_disk_cursor);
#    ifdef GOAT_TEST_STANDARD_DISK_CURSOR
    observe_standard_disk_cursor(&standard_disk_cursor, true);
#    endif
}

static void unlock_standard_disk(file_backend_t *file) {
    if (file->shared_standard_disk) {
        DWORD code = GetLastError();
        ReleaseSRWLockExclusive(&standard_disk_cursor);
        SetLastError(code);
    }
}
#endif

#ifdef _WIN32
static bool read_console(file_backend_t *file,
                         uint16_t *units,
                         size_t capacity,
                         size_t *used,
                         fs_error_t *error) {
    DWORD count;
    if (!ReadConsoleW(file->handle, units, (DWORD)capacity, &count, NULL))
        return fs_native_error(error, "ReadConsoleW", file->path);
    *used = count;
    return true;
}

static bool flush_console(standard_channel_t channel, fs_error_t *error) {
    if (fflush(channel == STANDARD_OUTPUT ? stdout : stderr) == 0)
        return true;
    return fs_fail(error, FS_IO, errno, "fflush", channel == STANDARD_OUTPUT ? "stdout" : "stderr");
}

static bool write_console(file_backend_t *file,
                          const uint16_t *units,
                          size_t length,
                          size_t *used,
                          fs_error_t *error) {
    DWORD count;
    if (!WriteConsoleW(file->handle, units, (DWORD)length, &count, NULL))
        return fs_native_error(error, "WriteConsoleW", file->path);
    *used = count;
    return true;
}
#endif

const console_io_t *get_console_io(file_backend_t *file) {
#ifdef _WIN32
    static const console_io_t console = {read_console, flush_console, write_console};
    DWORD mode;
    if (GetConsoleMode(file->handle, &mode))
        return &console;
#endif
    return NULL;
}

static file_backend_t *own_handle(native_file_t handle, const char *path) {
    file_backend_t *file = ALLOC(sizeof(*file) + strlen(path) + 1);
    file->handle = handle;
#ifdef _WIN32
    file->shared_standard_disk = false;
#endif
    strcpy(file->path, path);
    return file;
}

file_backend_t *open_file_backend(const char *path, unsigned flags, fs_error_t *error) {
    if (!fs_valid(path, error))
        return NULL;
    native_file_t handle = open_native(path, flags);
    if (handle == BAD_FILE) {
        fs_native_error(error, "open", path);
        return NULL;
    }
    return own_handle(handle, path);
}

file_backend_t *duplicate_standard_file(standard_channel_t channel, fs_error_t *error) {
    static const char *const names[] = {"stdin", "stdout", "stderr"};
    if ((unsigned)channel >= sizeof(names) / sizeof(*names)) {
        fs_fail(error, FS_INVALID, EINVAL, "duplicate", "");
        return NULL;
    }
    const char *name = names[channel];
#ifdef _WIN32
    FILE *stream = channel == STANDARD_INPUT ? stdin : channel == STANDARD_OUTPUT ? stdout : stderr;
    int fd = _fileno(stream);
    intptr_t original = fd >= 0 ? _get_osfhandle(fd) : -1;
    HANDLE handle;
    if (original == -1 || original == -2) {
        SetLastError(ERROR_INVALID_HANDLE);
        fs_native_error(error, "duplicate", name);
        return NULL;
    }
    if (!DuplicateHandle(GetCurrentProcess(),
                         (HANDLE)original,
                         GetCurrentProcess(),
                         &handle,
                         0,
                         FALSE,
                         DUPLICATE_SAME_ACCESS)) {
#else
    int handle;
    do {
        handle = fcntl((int)channel, F_DUPFD_CLOEXEC, 3);
    } while (handle < 0 && errno == EINTR);
    if (handle < 0) {
#endif
        fs_native_error(error, "duplicate", name);
        return NULL;
    }
    file_backend_t *file = own_handle(handle, name);
#ifdef _WIN32
    file->shared_standard_disk = GetFileType(handle) == FILE_TYPE_DISK;
#endif
    return file;
}

bool file_backend_can_seek(file_backend_t *file) {
#ifdef _WIN32
    if (GetFileType(file->handle) != FILE_TYPE_DISK)
        return false;
#else
    struct stat info;
    if (fstat(file->handle, &info) || !S_ISREG(info.st_mode))
        return false;
#endif
    int64_t position;
    return position_file_backend(file, FILE_FROM_CURRENT, 0, &position, NULL);
}

static bool position_file_backend_unlocked(file_backend_t *file,
                                           file_origin_t origin,
                                           int64_t offset,
                                           int64_t *position,
                                           fs_error_t *error) {
    int64_t base = 0;
#ifdef _WIN32
    LARGE_INTEGER value = {0};
    if (origin == FILE_FROM_END && !GetFileSizeEx(file->handle, &value))
        return fs_native_error(error, "size", file->path);
    if (origin == FILE_FROM_CURRENT
        && !SetFilePointerEx(file->handle, (LARGE_INTEGER){0}, &value, FILE_CURRENT))
        return fs_native_error(error, "tell", file->path);
    base = value.QuadPart;
#else
    if (origin == FILE_FROM_END) {
        struct stat info;
        if (fstat(file->handle, &info))
            return fs_native_error(error, "size", file->path);
        base = info.st_size;
    } else if (origin == FILE_FROM_CURRENT) {
        base = lseek(file->handle, 0, SEEK_CUR);
        if (base < 0)
            return fs_native_error(error, "tell", file->path);
    }
#endif
    if (base < 0 || offset < -base || offset > INT64_MAX - base)
        return fs_fail(error, FS_INVALID, EINVAL, "seek", file->path);
    int64_t target = base + offset;
    if (origin != FILE_FROM_CURRENT || offset) {
#ifdef _WIN32
        value.QuadPart = target;
        if (!SetFilePointerEx(file->handle, value, NULL, FILE_BEGIN))
            return fs_native_error(error, "seek", file->path);
#else
        if (lseek(file->handle, target, SEEK_SET) < 0)
            return fs_native_error(error, "seek", file->path);
#endif
    }
    *position = target;
    return true;
}

bool position_file_backend(file_backend_t *file,
                           file_origin_t origin,
                           int64_t offset,
                           int64_t *position,
                           fs_error_t *error) {
#ifdef _WIN32
    /* Keep the complete read/modify/set sequence (including a zero-offset
       seekability probe) indivisible with transfers on inherited aliases. */
    lock_standard_disk(file);
#endif
    bool ok = position_file_backend_unlocked(file, origin, offset, position, error);
#ifdef _WIN32
    unlock_standard_disk(file);
#endif
    return ok;
}

bool read_file_backend(file_backend_t *file,
                       void *data,
                       size_t size,
                       size_t *used,
                       fs_error_t *error) {
    *used = 0;
#ifdef _WIN32
    DWORD n;
    lock_standard_disk(file);
    BOOL ok = ReadFile(file->handle, data, size > MAXDWORD ? MAXDWORD : (DWORD)size, &n, NULL);
    unlock_standard_disk(file);
    if (!ok) {
        if (GetLastError() == ERROR_BROKEN_PIPE)
            return true;
        return fs_native_error(error, "read", file->path);
    }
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
    lock_standard_disk(file);
    BOOL ok = WriteFile(file->handle, data, size > MAXDWORD ? MAXDWORD : (DWORD)size, &n, NULL);
    unlock_standard_disk(file);
    if (!ok)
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
