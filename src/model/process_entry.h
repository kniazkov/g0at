/** @file process_entry.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Runtime entry gate for the future Process.create implementation.
 */
#pragma once

#include "object.h"

typedef enum {
    PROCESS_ENTRY_INVALID,
    PROCESS_ENTRY_FUNCTION,
    PROCESS_ENTRY_FILE
} process_entry_kind_t;

/** Validate the borrowed actual argument in the parent before any child allocation.
 * On success returns Goat null and sets kind; on failure returns INVALID_ARGUMENT.
 * No user code, lazy initializer, transfer or file access is performed here.
 */
operation_result_t
validate_process_entry(process_t *parent, const object_t *entry, process_entry_kind_t *kind);
