/** @file byte_array_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief ByteArray-backed streams. All operations run under the process execution lock.
 */
#pragma once
#include "lib/bytes/byte_buffer.h"
#include "lib/strings/stream_codec.h"
#include "stream.h"

void initialize_byte_array_stream_vtbl(const object_vtbl_t *prototype);
operation_result_t
open_byte_array_stream(object_t *array, object_t **args, uint16_t count, thread_t *thread);
bool is_byte_array_stream(const stream_object_t *stream);
bool byte_array_stream_open(const stream_object_t *stream);
void close_byte_array_stream(stream_object_t *stream);
operation_result_t transfer_byte_array_stream(stream_object_t *stream,
                                              stream_operation_t op,
                                              const byte_buffer_t *input,
                                              uint64_t count,
                                              thread_t *thread);

/** During GC reconciliation, close a surviving source of an unreachable wrapper. */
void close_marked_byte_array_stream(stream_object_t *source);
/** Copy bytes from the current cursor under the model lock. */
int read_byte_array_chunk(void *payload, uint8_t *out, size_t capacity, size_t *used);

/** Cross-process transfer: source storage is an ordinary graph edge. A closed
 * stream has no edge; shell preserves the cursor without sharing storage. */
object_t *byte_array_stream_transfer_source(const stream_object_t *stream);
object_t *create_byte_array_stream_transfer_shell(process_t *process,
                                                  const stream_object_t *source);
void link_byte_array_stream_transfer(object_t *shell, object_t *array);
