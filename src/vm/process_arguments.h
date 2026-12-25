/** @file process_arguments.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Rooted, independent process argument graph snapshot.
 */
#pragma once

#include "gc.h"
#include "vm/bytecode.h"

/** A single rooted positional argument array in an exclusively owned cold VM. */
typedef struct {
    process_t *process;
    object_t *array;
    gc_root_handle_t root;
} process_arguments_t;

typedef enum {
    PROCESS_ARGUMENTS_OK,
    PROCESS_ARGUMENTS_INVALID,
    PROCESS_ARGUMENTS_UNSUPPORTED,
    PROCESS_ARGUMENTS_CANCELLED,
    PROCESS_ARGUMENTS_FAILED
} process_arguments_status_t;

/** Test/host checkpoint after a new rooted node is registered, or a user shell
 * is linked. The parent lock
 * must not be released; the callback may collect the exclusively-owned child.
 * False cancels and rolls back the partial copy. Never execute Goat code here.
 */
typedef bool (*process_arguments_checkpoint_t)(void *context);

/** Snapshot all arguments with one identity table while the parent model lock
 * is held. Keep input roots live and child exclusively owned and idle. Output
 * must be zero initialized. On failure it remains zero and partial copies are
 * collected. No parent managed object or storage is retained by the result.
 */
process_arguments_status_t copy_process_arguments(process_t *parent,
                                                  process_t *child,
                                                  object_array_t arguments,
                                                  process_arguments_checkpoint_t checkpoint,
                                                  void *context,
                                                  process_arguments_t *out);

/** Also supply borrowed standalone images when available so field declaration
 * units map to the exact corresponding child image. Module file sets are
 * matched independently via their immutable image identity. */
process_arguments_status_t
copy_process_arguments_with_code(process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code,
                                 object_array_t arguments,
                                 process_arguments_checkpoint_t checkpoint,
                                 void *context,
                                 process_arguments_t *out);

/** Borrow the copied positions until release. */
object_array_t process_argument_values(const process_arguments_t *arguments);
/** Drop the positional root, including empty snapshots; NULL is allowed. */
void release_process_arguments(process_arguments_t *arguments);

/** Capture and publish the same read-only positional array as the cold VM's
 * Process.current().arguments. Used by both function and file launch; no second
 * graph copy at admission. The VM owns it as an ordinary traced process root.
 * An already published array, including an empty one, cannot be replaced. */
process_arguments_status_t
capture_process_launch_arguments(process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code,
                                 object_array_t arguments,
                                 process_arguments_checkpoint_t checkpoint,
                                 void *context);

/** Internal direct-entry callers already own all values in the destination VM.
 * Publish only a new read-only outer array; never copy its element graphs. */
bool publish_owned_launch_arguments(process_t *child, object_array_t arguments);
