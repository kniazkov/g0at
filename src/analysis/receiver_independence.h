/** @file receiver_independence.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative source proof for scalar bodies that cannot observe a receiver.
 */
#ifndef GOAT_ANALYSIS_RECEIVER_INDEPENDENCE_H
#define GOAT_ANALYSIS_RECEIVER_INDEPENDENCE_H

#include "analysis/lattice.h"
#include "graph/node.h"

/** Inspect resolved source for exactly this scalar argument signature.
 * A true result is not native admission or a statement about a loaded image.
 */
bool source_receiver_independent(const node_t *function,
                                 const lattice_element_t *const *types,
                                 size_t count);

#endif
