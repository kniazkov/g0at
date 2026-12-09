/** @file file_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Managed owner of an independently opened binary file.
 */
#pragma once
#include "lib/files/file_backend.h"
#include "stream.h"

void initialize_file_stream_vtbl(const object_vtbl_t *prototype);
operation_result_t open_file_stream(object_t **args, uint16_t count, thread_t *thread);

typedef bool (*native_stream_position_t)(void *payload,
                                         file_origin_t origin,
                                         int64_t offset,
                                         int64_t *position,
                                         fs_error_t *error);
/** Wrap one owned control in a managed ByteStream. */
object_t *create_native_byte_stream(process_t *process,
                                    resource_control_t *control,
                                    const byte_stream_backend_t *bytes,
                                    unsigned capabilities,
                                    native_stream_position_t position);
int file_stream_status(bool ok, fs_error_t *error);
object_t *file_stream_error(process_t *process, int status);
