/** @file native_links.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Snapshot-local linking of proven direct module calls.
 */
#pragma once

#include "lib/memory/arena.h"

#include <goat/module_abi.h>

/** Snapshot node index and variant-local specialization, with the expected ABI contract.
 * Tags use GOAT_MODULE_* values. The loader must prove any additional guards separately.
 */
typedef struct {
    size_t module;
    uint32_t specialization;
    uint32_t function;
    uint32_t result;
    size_t arity;
    const uint32_t *parameters;
} native_link_signature_t;

/** One validated definition. Imports are ordered by generated call slot.
 * Service bits are local to the loader, shared by all definitions in one link operation.
 */
typedef struct {
    native_link_signature_t signature;
    goat_module_adapter_v2 adapter;
    uint64_t required_services;
    size_t import_count;
    const native_link_signature_t *imports;
} native_link_definition_t;

/** A slot points to the callee's adapter AND its own import table, even in a cycle. */
typedef struct native_link_table_t {
    goat_module_adapter_v2 adapter;
    size_t count;
    const struct native_link_table_t *const *slots;
} native_link_table_t;

/** Build one table per input definition in input order without invoking code.
 * Unavailable entries have no adapter or slots. NULL denotes empty or malformed input.
 * The arena owns the tables. The snapshot must keep all supplying libraries loaded.
 * Only the duration of this call requires the input arrays.
 */
const native_link_table_t *link_native_modules(arena_t *arena,
                                               const native_link_definition_t *definitions,
                                               size_t count,
                                               uint64_t available_services);
