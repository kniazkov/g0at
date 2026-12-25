/** @file cold_child.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal cold child VM preparation; no execution or public Process.create.
 */
#pragma once

#include "module_loading.h"
#include "process_arguments.h"

typedef struct cold_child_t cold_child_t;

typedef enum {
    COLD_CHILD_OK,
    COLD_CHILD_INVALID_ENTRY,
    COLD_CHILD_INVALID_SOURCE,
    COLD_CHILD_PREPARATION_FAILED,
    COLD_CHILD_CANCELLED
} cold_child_status_t;

typedef enum {
    COLD_CHILD_LEASE_READY,
    COLD_CHILD_VM_READY,
    COLD_CHILD_ENTRY_READY,
    COLD_CHILD_ROOT_READY
} cold_child_stage_t;

/** Optional internal cancellation/checkpoint hook. False rolls back all work.
 * The callback may not touch the partially prepared VM or execute Goat code.
 */
typedef bool (*cold_child_checkpoint_t)(cold_child_stage_t stage, void *context);

/** Validate a borrowed actual parent function and its exact source image.
 * Exactly one code source is supplied: a live standalone wrapper, or a live
 * module snapshot belonging to parent. Hold the parent lock while calling.
 * The resolved startup path is explicit, and is never reopened here.
 * On success returns an independent idle VM with a rooted entry; caller owns it.
 * On any refusal out is NULL. File-string entries, argument transfer and the
 * first-call executor are separate tasks. No parent managed reference is kept.
 */
cold_child_status_t prepare_cold_child(process_t *parent,
                                       object_t *entry,
                                       const bytecode_t *standalone,
                                       module_snapshot_t *parent_snapshot,
                                       const char *canonical_path,
                                       cold_child_checkpoint_t checkpoint,
                                       void *checkpoint_context,
                                       cold_child_t **out);

/** Cold file entry: validate/copy an actual nonempty path string without opening
 * it. The runtime is created now; the launch identity, source and native code
 * are resolved only in run_cold_child after stream configuration. */
cold_child_status_t prepare_cold_file_child(process_t *parent,
                                            object_t *entry,
                                            cold_child_checkpoint_t checkpoint,
                                            void *checkpoint_context,
                                            cold_child_t **out);

/** Resolve the actual defining image of a runtime entry, or copy its filename.
 * No parent-managed value is retained; caller holds parent's model lock. */
cold_child_status_t
prepare_cold_child_from_entry(process_t *parent, object_t *entry, cold_child_t **out);

/** Capture arguments exactly once while still cold, with parent model lock held.
 * This is shared by both future public creation paths. On failure the cold child
 * remains unmodified, allowing the caller to discard or retry preparation.
 */
process_arguments_status_t capture_cold_child_arguments(cold_child_t *child,
                                                        process_t *parent,
                                                        const bytecode_t *source_code,
                                                        object_array_t arguments,
                                                        process_arguments_checkpoint_t checkpoint,
                                                        void *context);

/** Borrow the captured positional list, until child destruction. */
object_array_t cold_child_arguments(const cold_child_t *child);

/** Execute the first call once, only on explicit host admission. Arguments are
 * already child-owned; a captured list is used when explicit arguments are absent.
 * Passing explicit arguments alongside captured arguments is invalid.
 * Invalid ownership does not consume
 * admission; a real loader/VM start attempt does. Returns VM-local exit/status.
 */
int run_cold_child(cold_child_t *child,
                   const module_loading_options_t *options,
                   object_t *const *arguments,
                   uint16_t count);

/** Borrowed views; valid until cancellation/destruction. */
process_t *cold_child_process(const cold_child_t *child);
object_t *cold_child_entry(const cold_child_t *child);
bytecode_t *cold_child_code(const cold_child_t *child);
module_snapshot_t *cold_child_snapshot(const cold_child_t *child);

/** Release the entry root, cold runtime and immutable lease. NULL is allowed. */
void destroy_cold_child(cold_child_t *child);
