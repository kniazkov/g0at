/** @file process_entry.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Compile-time checks of the builtin Process.create entry argument.
 */
#pragma once

#include "common/compilation_error.h"

/** Inspect bound, unoptimized syntax after the lexical independence proof.
 * Unknown entries remain subject to validation of the actual runtime value.
 */
void validate_process_create_entries(const node_t *node,
                                     arena_t *errors_arena,
                                     compilation_error_t **errors);
