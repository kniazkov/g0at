/** @file standard_disk_cursor_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Windows duplicated disk cursor control and real competing transfers.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/files/file_backend.h"
#include "lib/platform/windows_target.h"
#include "lib/threads/os_thread.h"

#include <assert.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

enum {
    WRITERS = 4,
    RECORDS = 512,
    PROBES = 2048
};

typedef struct {
    uint32_t writer, serial, guard;
} record_t;

typedef struct {
    FILE *file;
    int saved_out, saved_err;
} redirect_t;

static void signal_event(HANDLE event) {
    assert(SetEvent(event));
}

static void wait_event(HANDLE event) {
    assert(WaitForSingleObject(event, 15000) == WAIT_OBJECT_0);
}

static HANDLE event(void) {
    HANDLE result = CreateEventW(NULL, TRUE, FALSE, NULL);
    assert(result);
    return result;
}

static redirect_t redirect_disk(void) {
    redirect_t r = {fopen("standard-disk-cursor.bin", "w+b"), _dup(1), _dup(2)};
    assert(r.file && r.saved_out >= 0 && r.saved_err >= 0);
    assert(!fflush(stdout) && !fflush(stderr));
    /* Both CRT descriptors now alias one synchronous disk file object. */
    assert(!_dup2(_fileno(r.file), 1) && !_dup2(1, 2));
    return r;
}

static void restore_channels(redirect_t *r) {
    assert(!_dup2(r->saved_out, 1) && !_dup2(r->saved_err, 2));
    assert(!_close(r->saved_out) && !_close(r->saved_err));
}

static void finish_disk(redirect_t *r) {
    assert(!fclose(r->file));
    assert(!remove("standard-disk-cursor.bin"));
}

static HANDLE raw_duplicate(int fd) {
    HANDLE h;
    assert(DuplicateHandle(GetCurrentProcess(),
                           (HANDLE)_get_osfhandle(fd),
                           GetCurrentProcess(),
                           &h,
                           0,
                           FALSE,
                           DUPLICATE_SAME_ACCESS));
    return h;
}

/* The production source is compiled separately with a test-only observation
 * hook. Nothing in the ordinary library or public ABI can call this hook. */
static _Thread_local unsigned role;
static HANDLE probe_locked, writer_attempt, release_probe, writer_acquired;

void observe_standard_disk_cursor(SRWLOCK *lock, bool acquired) {
    assert(role != 3); /* unrelated backend must never enter the shared guard */
    if (role == 1 && acquired) {
        signal_event(probe_locked);
        wait_event(release_probe);
    } else if (role == 2 && !acquired) {
        /* This is a real contention check, not an assumption based on sleep. */
        assert(!TryAcquireSRWLockExclusive(lock));
        signal_event(writer_attempt);
    } else if (role == 2 && acquired) {
        assert(WaitForSingleObject(release_probe, 0) == WAIT_OBJECT_0);
        signal_event(writer_acquired);
    }
}

typedef struct {
    file_backend_t *file;
    int64_t position;
} gate_task_t;

static void *held_probe(void *data) {
    gate_task_t *task = data;
    role = 1;
    assert(position_file_backend(task->file, FILE_FROM_CURRENT, 0, &task->position, NULL));
    role = 0;
    return NULL;
}

static void *waiting_writer(void *data) {
    file_backend_t *file = data;
    role = 2;
    size_t used;
    assert(write_file_backend(file, "word", 4, &used, NULL) && used == 4);
    role = 0;
    return NULL;
}

static void join_worker(os_thread_t *thread) {
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(thread) == OS_THREAD_OK);
}

static void private_control(void) {
    role = 3;
    file_backend_t *a =
        open_file_backend("standard-private.bin",
                          FILE_OPEN_READ | FILE_OPEN_WRITE | FILE_OPEN_CREATE | FILE_OPEN_TRUNCATE,
                          NULL);
    file_backend_t *b = open_file_backend("standard-private.bin", FILE_OPEN_READ, NULL);
    size_t used;
    int64_t pos;
    assert(a && b && file_backend_can_seek(a) && file_backend_can_seek(b));
    assert(write_file_backend(a, "x", 1, &used, NULL) && used == 1);
    assert(position_file_backend(b, FILE_FROM_CURRENT, 0, &pos, NULL) && pos == 0);
    assert(close_file_backend(&a, NULL) && close_file_backend(&b, NULL));
    assert(!remove("standard-private.bin"));
    role = 0;
}

static void deterministic_alias(void) {
    redirect_t r = redirect_disk();
    gate_task_t probe = {duplicate_standard_file(STANDARD_OUTPUT, NULL), -1};
    file_backend_t *writer = duplicate_standard_file(STANDARD_ERROR, NULL);
    assert(probe.file && writer);
    probe_locked = event();
    writer_attempt = event();
    release_probe = event();
    writer_acquired = event();
    os_thread_t *a, *b;
    assert(create_os_thread(&a, held_probe, &probe, 0) == OS_THREAD_OK);
    wait_event(probe_locked);
    assert(create_os_thread(&b, waiting_writer, writer, 0) == OS_THREAD_OK);
    wait_event(writer_attempt);
    assert(WaitForSingleObject(writer_acquired, 0) == WAIT_TIMEOUT);
    private_control(); /* Must not block behind an inherited disk cursor. */
    signal_event(release_probe);
    join_worker(a);
    join_worker(b);
    assert(WaitForSingleObject(writer_acquired, 0) == WAIT_OBJECT_0);
    assert(probe.position == 0);
    int64_t pos;
    assert(position_file_backend(writer, FILE_FROM_CURRENT, 0, &pos, NULL) && pos == 4);
    assert(!position_file_backend(writer, FILE_FROM_CURRENT, INT64_MIN, &pos, NULL));
    assert(position_file_backend(probe.file, FILE_FROM_BEGIN, 0, &pos, NULL) && pos == 0);
    char payload[4];
    size_t used;
    assert(read_file_backend(writer, payload, sizeof(payload), &used, NULL) && used == 4
           && !memcmp(payload, "word", 4));
    assert(close_file_backend(&probe.file, NULL) && close_file_backend(&writer, NULL));
    assert(CloseHandle(probe_locked) && CloseHandle(writer_attempt) && CloseHandle(release_probe)
           && CloseHandle(writer_acquired));
    restore_channels(&r);
    assert(!fseek(r.file, 0, SEEK_SET) && fread(payload, 1, 4, r.file) == 4
           && !memcmp(payload, "word", 4) && fgetc(r.file) == EOF);
    finish_disk(&r);
}

typedef struct {
    file_backend_t *file;
    HANDLE raw, ready, start;
    unsigned writer;
    bool probe;
} stress_task_t;

static void *stress_worker(void *data) {
    stress_task_t *task = data;
    signal_event(task->ready);
    wait_event(task->start);
    if (task->probe) {
        for (unsigned i = 0; i < PROBES; ++i) {
            if (task->file) {
                int64_t position;
                assert(position_file_backend(task->file, FILE_FROM_CURRENT, 0, &position, NULL));
            } else {
                LARGE_INTEGER position;
                assert(SetFilePointerEx(task->raw, (LARGE_INTEGER){0}, &position, FILE_CURRENT));
            }
        }
    } else {
        for (unsigned i = 0; i < RECORDS; ++i) {
            record_t record = {task->writer, i, UINT32_C(0x1adaf00d)};
            if (task->file) {
                size_t used;
                assert(write_file_backend(task->file, &record, sizeof(record), &used, NULL)
                       && used == sizeof(record));
            } else {
                DWORD used;
                assert(WriteFile(task->raw, &record, sizeof(record), &used, NULL)
                       && used == sizeof(record));
            }
        }
    }
    return NULL;
}

static bool check_records(FILE *file, const char *name) {
    assert(!fseek(file, 0, SEEK_SET));
    bool seen[WRITERS][RECORDS] = {{false}};
    unsigned valid = 0, duplicates = 0, malformed = 0;
    size_t size;
    record_t record;
    while ((size = fread(&record, 1, sizeof(record), file))) {
        if (size != sizeof(record) || record.writer >= WRITERS || record.serial >= RECORDS
            || record.guard != UINT32_C(0x1adaf00d)) {
            ++malformed;
            continue;
        }
        if (seen[record.writer][record.serial])
            ++duplicates;
        else {
            seen[record.writer][record.serial] = true;
            ++valid;
        }
    }
    assert(!ferror(file));
    printf("%s: unique %u/%u, duplicate %u, malformed %u\n",
           name,
           valid,
           WRITERS * RECORDS,
           duplicates,
           malformed);
    return valid == WRITERS * RECORDS && !duplicates && !malformed;
}

static bool stress(bool raw, bool probe) {
    redirect_t r = redirect_disk();
    HANDLE start = event();
    stress_task_t tasks[WRITERS + 1] = {0};
    os_thread_t *threads[WRITERS + 1];
    unsigned count = WRITERS + (probe ? 1 : 0);
    for (unsigned i = 0; i < count; ++i) {
        int fd = i % 2 ? 2 : 1;
        tasks[i] =
            (stress_task_t){.ready = event(), .start = start, .writer = i, .probe = i == WRITERS};
        if (raw)
            tasks[i].raw = raw_duplicate(fd);
        else {
            tasks[i].file =
                duplicate_standard_file(fd == 1 ? STANDARD_OUTPUT : STANDARD_ERROR, NULL);
            assert(tasks[i].file);
        }
        assert(create_os_thread(&threads[i], stress_worker, &tasks[i], 0) == OS_THREAD_OK);
    }
    for (unsigned i = 0; i < count; ++i)
        wait_event(tasks[i].ready);
    signal_event(start);
    for (unsigned i = 0; i < count; ++i) {
        join_worker(threads[i]);
        assert(CloseHandle(tasks[i].ready));
        if (raw)
            assert(CloseHandle(tasks[i].raw));
        else
            assert(close_file_backend(&tasks[i].file, NULL));
    }
    assert(CloseHandle(start));
    restore_channels(&r);
    bool exact = check_records(r.file,
                               raw ? (probe ? "raw with probes" : "raw writers only")
                                   : "serialized backend with probes");
    finish_disk(&r);
    return exact;
}

static void non_disk_control(void) {
    int saved = _dup(1), ends[2];
    assert(saved >= 0 && !_pipe(ends, 4096, _O_BINARY));
    assert(!_dup2(ends[1], 1) && !_close(ends[1]));
    role = 3;
    file_backend_t *pipe = duplicate_standard_file(STANDARD_OUTPUT, NULL);
    size_t used;
    char byte;
    assert(pipe && !file_backend_can_seek(pipe));
    assert(write_file_backend(pipe, "p", 1, &used, NULL) && used == 1);
    assert(_read(ends[0], &byte, 1) == 1 && byte == 'p');
    assert(close_file_backend(&pipe, NULL) && !_close(ends[0]));
    int nul = _open("NUL", _O_WRONLY | _O_BINARY);
    assert(nul >= 0 && !_dup2(nul, 1) && !_close(nul));
    file_backend_t *character = duplicate_standard_file(STANDARD_OUTPUT, NULL);
    assert(character && !file_backend_can_seek(character));
    assert(write_file_backend(character, "n", 1, &used, NULL) && used == 1);
    assert(close_file_backend(&character, NULL));
    role = 0;
    assert(!_dup2(saved, 1) && !_close(saved));
}

static void inherited_error_control(void) {
    FILE *fixture = fopen("standard-read-only.bin", "wb");
    assert(fixture && fputc('r', fixture) == 'r' && !fclose(fixture));
    int saved = _dup(1), readonly = _open("standard-read-only.bin", _O_RDONLY | _O_BINARY);
    assert(saved >= 0 && readonly >= 0 && !_dup2(readonly, 1) && !_close(readonly));
    file_backend_t *file = duplicate_standard_file(STANDARD_OUTPUT, NULL);
    assert(file);
    fs_error_t error = {0};
    size_t used;
    assert(!write_file_backend(file, "x", 1, &used, &error) && !used
           && error.native_code == ERROR_ACCESS_DENIED);
    clear_fs_error(&error);
    char byte;
    assert(read_file_backend(file, &byte, 1, &used, NULL) && used == 1 && byte == 'r');
    assert(close_file_backend(&file, NULL) && !_dup2(saved, 1) && !_close(saved));
    assert(!remove("standard-read-only.bin"));
}

int main(void) {
    deterministic_alias();
    non_disk_control();
    inherited_error_control();
    (void)stress(true, false);
    /* A raw observed loss would identify the underlying Win32 race. A clean
       run is not proof of absence; this deliberately unsafe control reports
       the outcome without requiring a particular OS scheduling result. */
    (void)stress(true, true);
    assert(stress(false, true));
    return 0;
}
