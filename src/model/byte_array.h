/** @file byte_array.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Builtin prototype and exclusively owned ByteArray storage.
 * Model operations require the process execution lock or exclusive access.
 * snapshot_byte_array_range acquires that same lock internally for native callers.
 */
#pragma once
#include "lib/bytes/byte_buffer.h"
#include "object.h"
/** @brief Immutable root prototype. */
object_t *get_byte_array_proto(void);
/** @brief Borrow own storage; never search ancestors.
 * Requires the owning process execution lock or exclusive access to the process.
 * Keep that protection from bounds checks through the last byte access, including
 * length-field and GC-accounting updates. Never retain a view across suspension.
 * This is an internal model API, not a concurrent native buffer API.
 */
byte_buffer_t *get_byte_array_storage(const object_t *obj);
/** @brief Internal allocation after validation; caller owns the process lock. */
byte_buffer_t *initialize_byte_array_storage(object_t *obj);
/** @brief Idempotent builtin construction with own readonly length. */
operation_result_t initialize_byte_array(object_t *receiver);
/** @brief Clone/flat payload copy without rerunning init. */
void copy_byte_array_storage(object_t *target, const object_t *source);
/** @brief Strict bytes for payload receivers; ordinary fallback for other objects. */
operation_result_t byte_array_get_index(process_t *process, object_t *obj, object_array_t indices);
/** @brief Strict indexed write; does not grow the buffer. */
operation_result_t
byte_array_set_index(process_t *process, object_t *obj, object_array_t indices, object_t *value);

/** @brief Whether indexed access uses ordinary property/access/module semantics. */
bool byte_array_property_index(const object_t *obj, bool store);

/** @brief Fresh literal instance, owned by caller, with copied bytes. */
operation_result_t create_byte_array_literal(thread_t *thread, const uint8_t *bytes, size_t size);

/** @brief Canonical uppercase hex snapshot with checked allocation size. */
string_value_t byte_array_snapshot(const object_t *obj);

/** @brief Checked allocation size for hex text including its terminator. */
bool byte_array_hex_size(size_t count, size_t *bytes);

/** @brief Copy a consistent byte range into an empty, caller-owned native buffer.
 * Acquires the owning process execution mutex (recursive callers keep their depth).
 * NULL length selects the remaining bytes; offset==size accepts an empty range.
 * False means invalid receiver/range/output; output remains unchanged. Allocation
 * failure follows ALLOC policy. Output must be initialized to {0}, independently
 * owned, and must not alias model storage. Destroy it with byte_buffer_destroy.
 * Caller keeps the process alive and the source rooted throughout the call (a
 * retained reference alone is not a tracing root). This function does not observe
 * module access or publish a GC participant: model callers do that before entry.
 * After return, the copy is usable without the process lock or a live source.
 * A caller already holding execution protection must release it through the GC
 * wait protocol before performing blocking output; this helper does not do I/O.
 */
bool snapshot_byte_array_range(const object_t *source,
                               size_t offset,
                               const size_t *length,
                               byte_buffer_t *output);

/** Write independent snapshot bytes, growing and refreshing length under the model lock. */
bool write_byte_array_bytes(object_t *array, uint64_t position, const byte_buffer_t *input);
