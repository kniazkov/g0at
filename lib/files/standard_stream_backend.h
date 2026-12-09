/** @file standard_stream_backend.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Binary standard channel for a single serialized owner.
 */
#pragma once
#include "file_backend.h"

typedef struct standard_stream_backend_t standard_stream_backend_t;
standard_stream_backend_t *open_standard_stream_backend(standard_channel_t channel,
                                                        fs_error_t *error);
bool standard_stream_can_seek(standard_stream_backend_t *stream);
bool position_standard_stream(standard_stream_backend_t *stream,
                              file_origin_t origin,
                              int64_t offset,
                              int64_t *position,
                              fs_error_t *error);
bool read_standard_stream(standard_stream_backend_t *stream,
                          void *data,
                          size_t size,
                          size_t *used,
                          fs_error_t *error);
bool write_standard_stream(standard_stream_backend_t *stream,
                           const void *data,
                           size_t size,
                           size_t *used,
                           fs_error_t *error);
bool flush_standard_stream(standard_stream_backend_t *stream, fs_error_t *error);
bool close_standard_stream(standard_stream_backend_t **owner, fs_error_t *error);
