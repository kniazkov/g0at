/** @file console_io.h
 * @copyright 2026 Ivan Kniazkov
 * @brief UTF-16 system calls on an owned Windows console handle.
 */
#pragma once
#include "file_backend.h"

typedef struct {
    bool (*read)(file_backend_t *, uint16_t *, size_t, size_t *, fs_error_t *);
    bool (*flush)(standard_channel_t, fs_error_t *);
    bool (*write)(file_backend_t *, const uint16_t *, size_t, size_t *, fs_error_t *);
} console_io_t;

/** NULL for redirected handles and platforms with byte-oriented terminals. */
const console_io_t *get_console_io(file_backend_t *file);
