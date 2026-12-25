/** @file process_object.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal ownership of a created, not-yet-started Process handle.
 */
#pragma once

#include "process.h"

typedef struct cold_child_t cold_child_t;

/** These borrowed native views are not Goat properties or foreign managed refs.
 * Valid only while the parent-owned handle is retained under its model lock. */
cold_child_t *created_process_child(object_t *object);
process_completion_t *created_process_completion(object_t *object);
