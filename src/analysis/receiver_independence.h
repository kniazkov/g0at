/** @file receiver_independence.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative source proof for scalar bodies that cannot observe a receiver.
 */
#ifndef GOAT_ANALYSIS_RECEIVER_INDEPENDENCE_H
#define GOAT_ANALYSIS_RECEIVER_INDEPENDENCE_H

#include "analysis/lattice.h"
#include "graph/node.h"
#include "vm/bytecode.h"
#include "yyjson.h"

/** Inspect resolved source for exactly this scalar argument signature.
 * A true result is not native admission or a statement about a loaded image.
 */
bool source_receiver_independent(const node_t *function,
                                 const lattice_element_t *const *types,
                                 size_t count);

/** Exact scalar categories covered by the source proof; TOP means unsupported. */
lattice_type_t receiver_scalar_kind(const lattice_element_t *type);

/** Independent checker for a function record in a validated immutable image.
 * No metadata claim can bypass this closed stack program check. */
bool bytecode_receiver_independent(const bytecode_t *code,
                                   const bytecode_function_t *function,
                                   const lattice_type_t *arguments,
                                   size_t count,
                                   lattice_type_t result);

/** Match exact typed evidence to a validated module's bytecode identity and body.
 * Missing or old summaries decline evidence, never affect normal execution. */
bool corroborate_receiver_independence(const bytecode_t *code,
                                       const yyjson_val *function_record,
                                       uint32_t function_id,
                                       const lattice_type_t *arguments,
                                       size_t count,
                                       lattice_type_t result);

#endif
