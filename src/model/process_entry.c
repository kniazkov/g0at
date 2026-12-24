/** @file process_entry.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Validate actual entry values without starting child execution.
 */
#include "process_entry.h"

operation_result_t
validate_process_entry(process_t *parent, const object_t *entry, process_entry_kind_t *kind) {
    *kind = PROCESS_ENTRY_INVALID;
    if (!parent || !entry || (entry->process && entry->process != parent))
        return operation_exception(get_exception_invalid_argument());
    if (entry->vtbl->type == TYPE_STRING)
        *kind = PROCESS_ENTRY_FILE;
    else if (entry->process == parent && object_function_has_parent_independence(entry))
        *kind = PROCESS_ENTRY_FUNCTION;
    else
        return operation_exception(get_exception_invalid_argument());
    return operation_success(get_null_object());
}
