/**
 * @file launcher.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Function prototypes and structure definitions for launching the compiler and virtual
 * machine.
 *
 * The launcher owns compilation lifetimes and chooses source, module, binary or
 * interactive handling. Native preparation must finish before graph storage is
 * released; runtime wrappers must no longer borrow AST nodes. Errors are rendered
 * while their position/message arenas are still alive.
 * @see analyze, run
 */

#pragma once

#include "options.h"

/**
 * @brief Executes the compiler and/or virtual machine based on the provided options.
 * @return An integer representing the exit code of the execution. - `0` if successful. - A non-zero
 * value if an error occurred (e.g., invalid input file or execution failure).
 */
int go(options_t *opt);

/** Native host diagnostic state, independent of the initial VM's result. */
typedef struct {
    bool explicit_exit;    /**< The initial VM explicitly exited, including code zero. */
    bool detached_cleanup; /**< A retired child left a dispatched native disposer alive. */
} go_exit_diagnostics_t;

/** As go(), also report the two independent shutdown diagnostic conditions. */
int go_with_exit(options_t *opt, go_exit_diagnostics_t *diagnostics);

/** Report tracked allocations only for an ordinary, fully settled host exit.
 * Call after releasing CLI-owned options and arguments. Never wait for native cleanup. */
void go_report_exit_memory(const go_exit_diagnostics_t *diagnostics);
