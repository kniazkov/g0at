/** @file module_resource_stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared immutable bytes, released with the last stream's native close.
 */
#include "module_resource_stream.h"

#include "file_stream.h"
#include "module_files.h"
#include "process.h"
#include "resource_release.h"
#include "vm/gc_protocol.h"

#include <stdlib.h>
#include <string.h>

typedef struct resource_bytes {
    struct resource_bytes *next;
    size_t index, size, readers;
    uint8_t data[];
} resource_bytes_t;

struct module_resource_cache {
    os_mutex_t *mutex;
    const goat_module_container *container;
    resource_bytes_t *entries;
    module_resource_statistics_t statistics;
    bool owner;
};

typedef struct {
    module_resource_cache_t *cache;
    resource_bytes_t *entry;
    int64_t position;
} reader_t;

static void lock(module_resource_cache_t *cache) {
    if (lock_os_mutex(cache->mutex) != OS_THREAD_OK)
        abort();
}

static void unlock(module_resource_cache_t *cache) {
    if (unlock_os_mutex(cache->mutex) != OS_THREAD_OK)
        abort();
}

module_resource_cache_t *create_module_resource_cache(const goat_module_container *container) {
    if (!container)
        return NULL;
    module_resource_cache_t *cache = calloc(1, sizeof(*cache));
    if (!cache)
        return NULL;
    if (create_os_mutex(&cache->mutex) != OS_THREAD_OK) {
        free(cache);
        return NULL;
    }
    cache->container = container;
    cache->owner = true;
    return cache;
}

/* Last owner/reader decides destruction under the lock. No active opener can
 * outlive the module owner; existing readers retain only immutable copied bytes. */
static void unlock_and_maybe_free(module_resource_cache_t *cache) {
    bool destroy = !cache->owner && !cache->statistics.readers;
    unlock(cache);
    if (destroy) {
        if (destroy_os_mutex(cache->mutex) != OS_THREAD_OK)
            abort();
        free(cache);
    }
}

void destroy_module_resource_cache(module_resource_cache_t *cache) {
    if (!cache)
        return;
    lock(cache);
    cache->owner = false;
    cache->container = NULL;
    unlock_and_maybe_free(cache);
}

bool module_resource_statistics(module_resource_cache_t *cache, module_resource_statistics_t *out) {
    if (!cache || !out)
        return false;
    lock(cache);
    *out = cache->statistics;
    unlock(cache);
    return true;
}

typedef struct {
    resource_bytes_t *entry;
    size_t offset;
    bool overflow;
} copy_t;

static void copy_chunk(const void *data, size_t size, void *opaque) {
    copy_t *copy = opaque;
    if (size > copy->entry->size - copy->offset) {
        copy->overflow = true;
        return;
    }
    memcpy(copy->entry->data + copy->offset, data, size);
    copy->offset += size;
}

static int close_reader(void *opaque) {
    reader_t *reader = opaque;
    if (!reader->entry)
        return 0;
    module_resource_cache_t *cache = reader->cache;
    lock(cache);
    resource_bytes_t *entry = reader->entry;
    reader->entry = NULL;
    reader->cache = NULL;
    cache->statistics.readers--;
    if (!--entry->readers) {
        resource_bytes_t **link = &cache->entries;
        while (*link != entry)
            link = &(*link)->next;
        *link = entry->next;
        cache->statistics.bytes -= entry->size;
        cache->statistics.releases++;
        free(entry);
    }
    unlock_and_maybe_free(cache);
    return 0;
}

static void dispose_reader(void *opaque) {
    free(opaque);
}

zip_status_t open_module_resource_control(module_resource_cache_t *cache,
                                          zip_view_t name,
                                          resource_control_t **out) {
    if (out)
        *out = NULL;
    if (!cache || !out)
        return ZIP_INVALID;
    lock(cache);
    size_t index = 0, size = 0;
    uint16_t method = 0;
    zip_status_t status =
        goat_module_container_resource_info(cache->container, name, &index, &size, &method);
    if (status) {
        unlock(cache);
        return status;
    }
    if (cache->statistics.readers == SIZE_MAX) {
        unlock(cache);
        return ZIP_CAPACITY;
    }
    reader_t *reader = calloc(1, sizeof(*reader));
    if (!reader) {
        unlock(cache);
        return ZIP_MEMORY;
    }
    resource_bytes_t *entry = cache->entries;
    while (entry && entry->index != index)
        entry = entry->next;
    bool fresh = !entry;
    if (fresh) {
        if (size > SIZE_MAX - sizeof(*entry) || size > SIZE_MAX - cache->statistics.bytes
            || !(entry = malloc(sizeof(*entry) + size))) {
            free(reader);
            unlock(cache);
            return ZIP_MEMORY;
        }
        *entry = (resource_bytes_t){.index = index, .size = size};
        copy_t copy = {.entry = entry};
        status = goat_module_container_resource_visit(cache->container, name, copy_chunk, &copy);
        if (status || copy.overflow || copy.offset != size) {
            free(entry);
            free(reader);
            unlock(cache);
            return status ? status : ZIP_SIZE;
        }
    }
    /* The cache lock prevents a second decompression or observation before the
       complete buffer and the independently owned native control are ready. */
    resource_control_t *control = create_resource_control(reader, close_reader, dispose_reader);
    if (!control) {
        if (fresh)
            free(entry);
        free(reader);
        unlock(cache);
        return ZIP_MEMORY;
    }
    if (fresh) {
        entry->next = cache->entries;
        cache->entries = entry;
        cache->statistics.bytes += size;
        if (method == 8)
            cache->statistics.decompressions++;
    }
    entry->readers++;
    cache->statistics.readers++;
    reader->cache = cache;
    reader->entry = entry;
    unlock(cache);
    *out = control;
    return ZIP_SUCCESS;
}

/* A native operation lease pins this particular cursor until it completes;
 * the close callback cannot free the shared entry while a read is active. */
static int read_bytes(void *opaque, uint8_t *data, size_t capacity, size_t *used) {
    reader_t *reader = opaque;
    resource_bytes_t *entry = reader->entry;
    size_t length = 0;
    if ((uint64_t)reader->position < entry->size) {
        length = entry->size - (size_t)reader->position;
        if (length > capacity)
            length = capacity;
        if (length)
            memcpy(data, entry->data + (size_t)reader->position, length);
        reader->position += (int64_t)length;
    }
    *used = length;
    return 0;
}

static bool
position(void *opaque, file_origin_t origin, int64_t offset, int64_t *out, fs_error_t *error) {
    reader_t *reader = opaque;
    int64_t base = origin == FILE_FROM_CURRENT ? reader->position
                   : origin == FILE_FROM_END   ? (int64_t)reader->entry->size
                                               : 0;
    if (offset < -base || offset > INT64_MAX - base) {
        if (error)
            error->status = FS_INVALID;
        return false;
    }
    *out = reader->position = base + offset;
    return true;
}

static const byte_stream_backend_t backend = {.read = read_bytes};

object_t *wrap_module_resource_control(process_t *process, resource_control_t *control) {
    return create_native_byte_stream(process,
                                     control,
                                     &backend,
                                     STREAM_READABLE | STREAM_SEEKABLE,
                                     position);
}

operation_result_t
open_module_resource_stream(module_resource_cache_t *cache, zip_view_t name, thread_t *thread) {
    process_t *p = thread->process;
    module_initializer_pause_t pause = {0};
    if (!cache || !model_resource_cleanup_batch(p)
        || (os_mutex_depth(p->initialization_mutex) && !pause_module_initializer(p, &pause)))
        return operation_exception(get_exception_invalid_operation());
    gc_participant_t *wait = gc_call_wait_begin(thread);
    if (!wait) {
        resume_module_initializer(&pause);
        return operation_exception(get_exception_invalid_operation());
    }
    size_t depth = process_execution_suspend(p);
    resource_control_t *control = NULL;
    zip_status_t status = open_module_resource_control(cache, name, &control);
    process_execution_resume(p, depth);
    resume_module_initializer(&pause);
    gc_call_wait_end(wait);
    if (status)
        return operation_exception(get_exception_invalid_operation());
    return operation_success(wrap_module_resource_control(p, control));
}
