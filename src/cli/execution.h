/** @file execution.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Exclusive CLI ownership of VM resources and interactive session roots.
 */
#pragma once
#include "lib/collections/vector.h"
#include "lib/process/process_registry.h"
#include "model/extension_host.h"
#include "vm/gc.h"

typedef struct {
    object_t *variables; /**< Borrowed from root until process teardown. */
    gc_root_handle_t root;
} interactive_session_t;

/** Configure the idle CLI process once, copying its borrowed UTF-8 script arguments.
 * A NULL vector denotes an empty argument list. */
bool configure_cli_execution(process_t *process,
                             const vector_t *arguments,
                             process_registration_t *registration,
                             native_execution_mode_t child_native_mode,
                             extension_host_t *extension_host);
/** Restore the session frame and finish cleanup before the next VM entry.
 * The previous run has returned and all its workers have joined. */
void prepare_interactive_line(process_t *process,
                              interactive_session_t *session,
                              instr_index_t entry);
