/**
 * @file vm.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the virtual machine for the Goat programming language.
 *
 * The VM consumes prepared bytecode and model objects, not AST nodes. Host entry,
 * ordinary language calls and module initialization are different boundaries;
 * run_module_file is not permission to reenter an active VM. Language exit is
 * process termination, whereas host cancellation is a returning run result.
 */

#pragma once

#include "bytecode.h"
#include "model/module_files.h"
#include "model/process.h"

/**
 * @brief Runs bytecode in proc; the caller retains both objects.
 * The process is initialized automatically if needed.
 * A valid language exit terminates the entire OS process without returning.
 * Otherwise returns host cancellation status or nonzero on uncaught exception or
 * invalid bytecode. Termination bypasses user catch/finally and host destructors.
 * Uncaught values remain in the originating thread's exception field; other diagnostics are
 * incomplete.
 */
int run(process_t *proc, bytecode_t *code);

/** Borrow the running standalone image only for its owning module identity. */
const bytecode_t *vm_entry_bytecode(const process_t *process, const module_t *module);

/** Internal one-shot host function entry. Caller owns code/function/arguments,
 * all managed values must belong to proc, and local VM exit is configured first.
 * Bootstrap uses ordinary CALL dispatch, not a new OS worker or file initializer.
 */
int run_vm_function_entry(process_t *proc,
                          bytecode_t *code,
                          object_t *function,
                          object_t *const *arguments,
                          uint16_t count,
                          bool native_disabled);

/** @brief Execute one prepared module file through its once-only initialization gate.
 * The process retains the persistent scope and original failure. Included files
 * execute synchronously using fixed local links and never reopen source paths.
 * The caller frame, instruction pointer and operands survive this outer VM entry.
 * On failure the originating exception is stored in the main thread, as for run.
 * A matching frozen direct-launch entry is not a restricted initializer; nested
 * includes/imports are. Valid explicit exit terminates the OS process without returning.
 * Not a reentrant VM entry: invoke only when no run is active in this process.
 */
int run_module_file(process_t *proc, module_file_t *file);

/** @brief Starts an equal program thread invoking callable with retained arguments.
 * Called with the process execution lock held during an active run. The returned
 * integer is a process-local handle; failures are ordinary catchable exceptions.
 */
operation_result_t spawn_program_thread(thread_t *caller,
                                        object_t *callable,
                                        object_t *const *arguments,
                                        uint16_t count);
/** Register the actual onExit worker while holding the live parent's model lock.
 * The callback cannot begin until the caller publishes the child outcome and
 * releases that lock. On failure the caller still owns the registration. */
bool spawn_process_observer_worker(process_t *parent,
                                   struct process_observer_registration_t *registration,
                                   object_t *callback,
                                   object_t *child);
/** @brief Waits for a program thread; returns its result or its original exception.
 * Self/cyclic waits and waits during dynamic initialization are rejected.
 */
operation_result_t join_program_thread(thread_t *caller, uint64_t id);

/** @brief Internal synchronous callback. Only a reviewed builtin during an admitted CALL.
 * Borrow callable/receiver/arguments/live C values; every managed C local of the
 * caller must be included in live or independently rooted. Requires resource opt-in,
 * one model lock plus exactly the reviewed initializer wrappers. Refusal leaves
 * executor state unchanged.
 * Success returns an owned value; failure returns NULL and an owned exception.
 * Caller must clear failure (including trace). No recursive host run is enabled. */
object_t *vm_call_callback(thread_t *thread,
                           object_t *callable,
                           object_t *receiver,
                           object_t *const *arguments,
                           uint16_t count,
                           object_t *const *live,
                           size_t live_count,
                           exception_t *failure);
