/** @file encoded_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Character view of a byte stream, starting at its current cursor.
 */
#pragma once
#include "lib/bytes/byte_buffer.h"
#include "lib/strings/stream_codec.h"
#include "lib/threads/os_thread.h"
#include "stream.h"

typedef struct encoded_native_state_t encoded_native_state_t;
/** Native configuration is held by either the view or its queued operation. */
encoded_native_state_t *retain_encoded_native_state(stream_object_t *view);
void release_encoded_native_state(encoded_native_state_t *state);
bool *encoded_native_pending_lf(encoded_native_state_t *state);
void set_native_encoded_ending(encoded_native_state_t *state, const byte_buffer_t *ending);
bool append_native_encoded_ending(encoded_native_state_t *state, byte_buffer_t *bytes);

void initialize_encoded_stream_vtbl(const object_vtbl_t *prototype);
bool is_encoded_stream(const stream_object_t *stream);
/** Private gate of a text view; NULL for other streams. Native callers wait outside the VM. */
os_mutex_t *encoded_stream_gate(const stream_object_t *stream);
/** Request the shared source's close, flushing a writable native view first. */
bool request_encoded_stream_close(stream_object_t *view, resource_cleanup_batch_t *batch);
bool encoded_memory_stream_open(const stream_object_t *stream);
void close_encoded_memory_stream(stream_object_t *stream);
operation_result_t
open_encoded_stream(object_t *receiver, object_t **args, uint16_t count, thread_t *thread);
/** Called under the view gate. Store a validated ending or append the current one. */
void set_encoded_ending(stream_object_t *view, const byte_buffer_t *ending);
bool append_encoded_ending(stream_object_t *view, byte_buffer_t *bytes);
operation_result_t transfer_encoded_stream(stream_object_t *view,
                                           stream_object_t *source,
                                           stream_encoding_t encoding,
                                           bool *pending_lf,
                                           stream_operation_t op,
                                           object_t **args,
                                           uint16_t count,
                                           thread_t *thread);

/** A managed encoded view has no native resource control. Its source (if open)
 * is a graph edge to a ByteArray stream, not a native handle. */
bool is_managed_encoded_stream(const stream_object_t *stream);
object_t *encoded_stream_transfer_source(const stream_object_t *stream);
object_t *create_encoded_stream_transfer_shell(process_t *process, const stream_object_t *source);
void link_encoded_stream_transfer(object_t *shell, object_t *source);
