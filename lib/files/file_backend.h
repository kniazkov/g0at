/** @file file_backend.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Synchronous binary file operations for a single serialized owner.
 */
#pragma once
#include "file_open_mode.h"
#include "file_system.h"

typedef struct file_backend_t file_backend_t;

/** Open a validated, terminated UTF-8 path using flags from parse_file_open_mode(). */
file_backend_t *open_file_backend(const char *path, unsigned flags, fs_error_t *error);

typedef enum {
    STANDARD_INPUT,
    STANDARD_OUTPUT,
    STANDARD_ERROR
} standard_channel_t;

/** Own a non-inheritable duplicate of the host descriptor, sharing its OS position. */
file_backend_t *duplicate_standard_file(standard_channel_t channel, fs_error_t *error);

typedef enum {
    FILE_FROM_BEGIN,
    FILE_FROM_CURRENT,
    FILE_FROM_END
} file_origin_t;

/** True for regular, positionable files. Call while the handle is exclusively owned. */
bool file_backend_can_seek(file_backend_t *file);
/** Move the shared byte cursor; offset zero from current also queries its position. */
bool position_file_backend(file_backend_t *file,
                           file_origin_t origin,
                           int64_t offset,
                           int64_t *position,
                           fs_error_t *error);

/** Single transfers may be short. An empty successful read at EOF can be retried after growth. */
bool read_file_backend(file_backend_t *file,
                       void *data,
                       size_t size,
                       size_t *used,
                       fs_error_t *error);
bool write_file_backend(file_backend_t *file,
                        const void *data,
                        size_t size,
                        size_t *used,
                        fs_error_t *error);
/** No userspace buffer; flush does not request durable storage. */
bool flush_file_backend(file_backend_t *file, fs_error_t *error);
/** Consumes and clears the owner's pointer even on error. Repeated close is harmless. */
bool close_file_backend(file_backend_t **owner, fs_error_t *error);
