/** @file file_open_arguments.h
 * @copyright 2026 Ivan Kniazkov
 * @brief File stream arguments at the Goat/native boundary.
 */
#pragma once
#include "lib/files/file_open_mode.h"
#include "object.h"

typedef struct {
    char *path;     /**< Owned UTF-8 path, released by the caller with FREE(). */
    unsigned flags; /**< Combination of file_open_flag_t values. */
} file_open_arguments_t;

/** Validate one path and an optional mode under the model lock. On success
 * the output is independent of the Goat objects. On failure it is untouched. */
bool parse_file_open_arguments(object_t *const *args, uint16_t count, file_open_arguments_t *out);
