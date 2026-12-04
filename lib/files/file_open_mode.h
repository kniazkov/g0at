/** @file file_open_mode.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent file access and creation flags.
 */
#pragma once
#include "lib/collections/value.h"

typedef enum {
    FILE_OPEN_READ = 1u << 0,
    FILE_OPEN_WRITE = 1u << 1,
    FILE_OPEN_CREATE = 1u << 2,
    FILE_OPEN_TRUNCATE = 1u << 3,
    FILE_OPEN_APPEND = 1u << 4,
    FILE_OPEN_EXCLUSIVE = 1u << 5
} file_open_flag_t;

/** Parse an explicit mode. Returns zero for an invalid combination. */
unsigned parse_file_open_mode(string_view_t mode);
