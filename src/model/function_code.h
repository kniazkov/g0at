/** @file function_code.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Match a live proven function to its immutable code allocation.
 */
#pragma once

#include "object.h"
#include "vm/bytecode.h"

/** Borrowed parameter names of an actual dynamic function; other values are empty. */
object_array_t get_function_parameter_names(const object_t *function);

/** Returns a borrowed table record only for the exact image and proven body. */
const bytecode_function_t *resolve_parent_independent_function(const object_t *function,
                                                               const bytecode_t *code);
