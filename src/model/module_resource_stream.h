/** @file module_resource_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Lazy, immutable per-instance resource storage and independently owned cursors.
 */
#pragma once
#include "module/module_container.h"
#include "stream.h"

typedef struct module_resource_cache module_resource_cache_t;

typedef struct {
    size_t decompressions, releases, readers, bytes;
} module_resource_statistics_t;

/** One owner, borrowing the validated container until owner destruction.
 * Readers may survive owner destruction, but never access the borrowed archive. */
module_resource_cache_t *create_module_resource_cache(const goat_module_container *container);
void destroy_module_resource_cache(module_resource_cache_t *cache);

bool module_resource_statistics(module_resource_cache_t *cache, module_resource_statistics_t *out);

/** Opens independent control under the cache lock, without a model lock.
 * A failure publishes neither a cursor nor an incomplete cached buffer. */
zip_status_t open_module_resource_control(module_resource_cache_t *cache,
                                          zip_view_t name,
                                          resource_control_t **out);

/** Consumes one open control; caller holds the model lock. Managed lifetime,
 * explicit close and native operation leases follow the existing ByteStream contract. */
object_t *wrap_module_resource_control(process_t *process, resource_control_t *control);

/** Internal entry for a future binding (not a language builtin); caller holds the
 * execution lock and has a native cleanup/GC call scope. Exact name, no access
 * lookup beyond the supplied module instance. Name bytes must remain valid
 * across the suspended model lock; callers own their native name copy. */
operation_result_t
open_module_resource_stream(module_resource_cache_t *cache, zip_view_t name, thread_t *thread);
