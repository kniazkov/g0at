/** @file extension_function.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Managed function value bound to an exact verified module declaration.
 */
#pragma once
#include "object.h"

typedef struct module_files_t module_files_t;
typedef struct goat_module_container goat_module_container;
typedef struct yyjson_val yyjson_val;

/** Borrowed process-lifetime verified declaration, not a loaded symbol or a
 * Goat bytecode body. Group, key and declaration refer to immutable container
 * metadata. No pointer can be transferred to another VM.
 */
typedef struct {
    module_files_t *files;
    module_t *module; /**< Retained by the owning function access identity. */
    uint32_t file_id;
    const goat_module_container *container;
    const char *group;
    const char *key;
    const char *symbol;
    const yyjson_val *declaration;
} extension_function_binding_t;

/** Resolve a length-delimited local key in this exact declaring module/file.
 * No fallback to a name, path, host or caller module. Output borrows verified
 * metadata from the owning VM graph. Call under the model lock/exclusive access.
 */
/** Verify the same registered module/file and container without dereferencing a
 * stale metadata pointer. No variant selection or extension payload access.
 */
bool extension_binding_is_live(process_t *process, const extension_function_binding_t *binding);

bool resolve_extension_function_binding(process_t *process,
                                        module_t *module,
                                        uint32_t file_id,
                                        const char *key,
                                        size_t length,
                                        extension_function_binding_t *out);

/** Create an owned function for a verified local declaration in this VM.
 * Unknown keys/unverified module sets return NULL; the key buffer is borrowed
 * only during this call. Call under the model lock/exclusive access.
 */
object_t *create_extension_function_object(process_t *process,
                                           module_t *module,
                                           uint32_t file_id,
                                           const char *key,
                                           size_t length);

/** Borrow the binding for this function's lifetime; NULL for ordinary values. */
const extension_function_binding_t *get_extension_function_binding(const object_t *function);
