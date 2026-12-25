/** @file module_extension_contract.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal validated descriptor and declared ordinary export snapshot.
 */
#pragma once
#include "goat/extension.h"
#include "module_extension_bundle.h"

/** Borrowed addresses valid only while the exact mapped image remains pinned.
 * Metadata names borrow the immutable delivery. Descriptor is a copied v1
 * prefix, including optional callbacks only when fully present. */
typedef struct {
    const char *key;
    goat_extension_entry_v1 entry;
} goat_extension_checked_entry;

typedef struct {
    goat_extension_descriptor_v1_t descriptor;
    uint32_t declared_size; /**< Full producer extent; descriptor.struct_size is bounded to the
                               copied v1 prefix. */
    goat_extension_checked_entry *entries;
    size_t count;
} goat_extension_checked_contract;

/** Exact primary image only. Lookup/contains must not execute a symbol,
 * search dependencies, or use addresses outside the live mapping. */
typedef struct {
    bool (*lookup)(const void *, const char *, bool, const void **, size_t *);
    bool (*contains)(const void *, const void *, size_t, bool);
    const void *image;
} goat_extension_contract_reader;

void goat_extension_contract_clear(goat_extension_checked_contract *contract);

/** Validate the selected immutable group before the receiver reports ready.
 * Initialize out with {0}; clear a previous snapshot before reuse.
 * The host service table is an actual caller-owned full v1 table, not
 * inferred from producer metadata. No callbacks run. Failure leaves no
 * published contract and returns owned diagnostic text (FREE).
 * The receiver retains a rejected mapped handle for checked cleanup.
 */
bool goat_extension_contract_check(const goat_extension_lease *lease,
                                   const goat_extension_api_v1 *api,
                                   const goat_extension_contract_reader *reader,
                                   goat_extension_checked_contract *out,
                                   char **diagnostic);

goat_extension_entry_v1
goat_extension_contract_entry(const goat_extension_checked_contract *contract, const char *key);
