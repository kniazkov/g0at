/** @file process_argument_metadata.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Operation-local remapping of process argument declaration identities.
 */
#pragma once

#include "lib/collections/avl_tree.h"
#include "model/access.h"
#include "model/process.h"
#include "vm/bytecode.h"

typedef struct {
    process_t *parent, *child;
    const bytecode_t *source_code;
    bytecode_t *target_code;
    avl_tree_t *modules, *domains, *pending_units;
} argument_metadata_t;

/** Source images are borrowed only for the one protected traversal. */
void init_argument_metadata(argument_metadata_t *map,
                            process_t *parent,
                            process_t *child,
                            const bytecode_t *source_code,
                            bytecode_t *target_code);
/** Remap a module or bytecode declaration identity without retaining the source. */
module_t *argument_metadata_module(argument_metadata_t *map, module_t *source);
/** The same source domain always maps to the same independent destination domain. */
access_domain_t *argument_metadata_domain(argument_metadata_t *map, access_domain_t *source);
/** Only existing relocated domain grants; never invent a grant for an unvisited owner. */
access_domain_t *argument_metadata_existing_domain(argument_metadata_t *map,
                                                   access_domain_t *source);
/** Install any staged child declaration units only after success; release map leases. */
void finish_argument_metadata(argument_metadata_t *map, bool success);
