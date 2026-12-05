/** @file execution.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Exclusive CLI ownership of VM resources and interactive session roots.
 */
#pragma once
#include "vm/gc.h"

typedef struct {
    object_t *variables; /**< Borrowed from root until process teardown. */
    gc_root_handle_t root;
} interactive_session_t;

/** Configure the idle, exclusively owned CLI process before running Goat code. */
void configure_cli_execution(process_t *process);
/** Restore the session frame and finish cleanup before the next VM entry.
 * The previous run has returned and all its workers have joined. */
void prepare_interactive_line(process_t *process,
                              interactive_session_t *session,
                              instr_index_t entry);
