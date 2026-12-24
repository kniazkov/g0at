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

/** Internal graph transfer: borrowed closure and original native policy. */
object_t *function_code_closure(const object_t *function);
bool function_code_native_disabled(const object_t *function);
/** Replace the isolated shell's closure; caller reconstructs access metadata separately. */
bool set_function_code_closure(object_t *function, object_t *closure);
