/** @file module_native.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Per-call dispatch of validated module-v1 native specializations.
 */
#pragma once
#include "module/module_abi.h"
#include "module_files.h"
#include "thread.h"

/** A resolved adapter and readable immutable library ranges. All remain valid until
 * the binding's cleanup callback runs after the final program thread and objects.
 * readable must not call Goat code; it covers only trusted library-owned ranges.
 */
typedef struct module_native_entry_t {
    goat_module_adapter_v2 adapter;
    goat_module_readable readable;
    void *readable_state;
    const goat_module_import_table *imports; /**< Snapshot-owned typed table or NULL. */
    bool stop_poll_capable; /**< Proven by an immutable marker in the loaded image. */
    bool link_unavailable;  /**< A single specialization is unavailable, not the whole module. */
    bool integrity_failed;  /**< Corruption is terminal even in auto mode. */
    const char *failure_reason; /**< Borrowed stable resolver diagnostic on failure. */
    bool failure_reported;      /**< Resolver already emitted its once-only failure diagnostic. */
} module_native_entry_t;

/** Called only for a unique applicable specialization, never while testing guards.
 * The host resolver validates actual library ABI/symbols. It may cache the
 * loaded library. False means a load/ABI lookup failure before adapter entry.
 * The execution lock is held; a blocking loader may suspend/resume it itself.
 */
typedef bool (*module_native_resolver_t)(void *state,
                                         uint32_t specialization_id,
                                         const char *symbol,
                                         module_native_entry_t *out);
/** Bind one already schema-validated, platform-selected variant before execution.
 * Copies metadata; validates guards, function identity and formal arity. Returns
 * false without taking state ownership on invalid/repeated/late binding. Success
 * takes state ownership, released exactly once by cleanup (if non-NULL).
 * No library is opened. required affects selected load failures, not absence of a
 * matching call. The loader checks the main program before starting it in required mode.
 */
bool bind_module_files_native(module_files_t *files,
                              const yyjson_val *variant,
                              bool required,
                              module_native_resolver_t resolver,
                              void *state,
                              void (*cleanup)(void *));

/** Internal idle-only opt-in for a resolver audited to keep all managed owners
 * on the VM stack/registry and never reenter Goat or mutate the model. Default
 * embedding resolvers remain excluded. The production loader opts in only when
 * no custom writer or unreviewed diagnostic callback is installed. */
bool configure_module_native_gc_resolution(module_files_t *files, bool reviewed);

/** Read-only, under the execution lock, before any resolving load. False is
 * an ordinary guard miss, not a required-mode native load failure. */
bool configure_module_native_entry_guard(module_files_t *files, bool (*guard)(void *, uint32_t));

typedef struct module_native_binding_t module_native_binding_t;
/** Internal lifetime/access hooks; ordinary clients use bind_module_files_native. */
module_native_binding_t *module_files_native(const module_files_t *files);
bool set_module_files_native(module_files_t *files, module_native_binding_t *binding);
void destroy_module_native_binding(module_native_binding_t *binding);

/** Internal dispatch result. FALLBACK never consumes/re-evaluates arguments. */
typedef enum {
    MODULE_NATIVE_FALLBACK, /**< Execute the call in the VM. */
    MODULE_NATIVE_RETRY,    /**< Pure resource failure: replay this call with native disabled. */
    MODULE_NATIVE_COMPLETE, /**< The adapter has completed the call. */
    MODULE_NATIVE_ERROR,    /**< Native dispatch failed and cannot resume in the VM. */
} module_native_call_status_t;

/** Called only after normal VM access/file checks; module/body/file identify code.
 * Successful calls consume actual arguments and push a copied result. Errors are
 * terminal, with native_status, module/function diagnostic and origin trace set.
 */
module_native_call_status_t call_module_native(module_files_t *files,
                                               uint32_t file_id,
                                               uint32_t function_id,
                                               instr_index_t body,
                                               size_t formal_count,
                                               uint16_t actual_count,
                                               thread_t *thread);
