/** @file encoded_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Character view of a byte stream, starting at its current cursor.
 */
#pragma once
#include "lib/strings/stream_codec.h"
#include "lib/threads/os_thread.h"
#include "stream.h"

void initialize_encoded_stream_vtbl(const object_vtbl_t *prototype);
bool is_encoded_stream(const stream_object_t *stream);
/** Private gate of a text view; NULL for other streams. Native callers wait outside the VM. */
os_mutex_t *encoded_stream_gate(const stream_object_t *stream);
bool encoded_memory_stream_open(const stream_object_t *stream);
void close_encoded_memory_stream(stream_object_t *stream);
operation_result_t
open_encoded_stream(object_t *receiver, object_t **args, uint16_t count, thread_t *thread);
operation_result_t transfer_stream_character(stream_object_t *source,
                                             stream_encoding_t encoding,
                                             stream_operation_t op,
                                             object_t **args,
                                             thread_t *thread);
