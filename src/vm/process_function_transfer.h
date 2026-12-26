/** @file process_function_transfer.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Operation-local provenance and isolated function shell reconstruction.
 */
#pragma once
#include "lib/collections/avl_tree.h"
#include "vm/module_snapshot.h"
#include "vm/standalone_images.h"

typedef struct {
    process_t *parent, *child;
    const bytecode_t *source_code;
    bytecode_t *target_code;       /**< Matching default image, may be mapped during preflight. */
    bytecode_t *entry_target_code; /**< Original child launch image, never replaced by traversal. */
    avl_tree_t *functions;
    standalone_image_t *images_before;
    module_snapshot_t *graphs_before;
    module_files_t *files_before;
} function_transfer_plan_t;

void init_function_transfer_plan(function_transfer_plan_t *plan,
                                 process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code);
/** Record positive exact-image evidence; unproved values have no record. */
void plan_graph_function(function_transfer_plan_t *plan, object_t *source);
/** Establish all source lease correspondences before object/module metadata copying. */
void prepare_graph_function_images(function_transfer_plan_t *plan);
/** Construct one independent body from checked immutable descriptors. */
object_t *create_graph_function_shell(function_transfer_plan_t *plan, object_t *source);
/** Release plan and on failure roll back new image/graph tenancy after GC. */
void finish_function_transfer_plan(function_transfer_plan_t *plan, bool success);
