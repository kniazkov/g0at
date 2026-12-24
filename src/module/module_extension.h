/** @file module_extension.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Select verified extension declarations without extracting or loading code.
 */
#pragma once
#include "module_native.h"

/** One supported extension ABI and the highest service revision implemented by the VM.
 * This table is independent of the specialization ABI and derives from the actual
 * service table, never from the SDK used to build an extension. */
typedef struct {
    uint32_t abi_version;
    uint32_t api_revision;
} goat_extension_abi_support;

typedef enum {
    GOAT_EXTENSION_SELECTED,
    GOAT_EXTENSION_INVALID_ARGUMENT,
    GOAT_EXTENSION_UNKNOWN_GROUP,
    GOAT_EXTENSION_INVALID_METADATA,
    GOAT_EXTENSION_NO_MATCH,
    GOAT_EXTENSION_AMBIGUOUS
} goat_extension_selection_status;

/** Diagnostic for one candidate; profile and variant are borrowed from the
 * immutable container. A zero available_revision means ABI not implemented.
 * Platform reasons distinguish unknown required minima from unknown host facts. */
typedef struct {
    const char *profile;
    const yyjson_val *variant;
    goat_native_compatibility_result platform;
    uint32_t required_abi, required_revision, available_revision;
    bool abi_supported, revision_supported, compatible;
} goat_extension_candidate;

/** Borrowed selected profile/variant only on success. Every non-success clears
 * both pointers; match_count distinguishes ambiguity from no match. */
typedef struct {
    const char *profile;
    const yyjson_val *variant;
    size_t match_count;
} goat_extension_selection;

/** Called synchronously once per candidate in container metadata order. The
 * candidate struct itself is borrowed only for the callback; copy scalar
 * diagnostics if they must outlive it. Do not destroy the container in callback. */
typedef void (*goat_extension_diagnostic)(const goat_extension_candidate *candidate, void *context);

/** Select exactly one compatible variant of the named group in an already
 * verified container. A group name is exact (case-sensitive). An empty support
 * table allows no variant; nonempty tables require unique, positive ABI/revision
 * pairs. Availability is caller-provided, not inferred from producer data.
 * Other groups are not considered. All candidates are compared, including no-match
 * and ambiguous cases. This is metadata-only and does not access archive payloads,
 * open files, load libraries, execute code, initialize state or implement policy.
 * No allocation, retained callback state or mutation; safe for concurrent callers
 * with separate output/callback state while the immutable container remains alive.
 */
goat_extension_selection_status
goat_module_extension_select(const goat_module_container *container,
                             const char *group_name,
                             const goat_native_environment *environment,
                             const goat_extension_abi_support *supported,
                             size_t support_count,
                             goat_extension_selection *out,
                             goat_extension_diagnostic diagnostic,
                             void *context);

/** Stable English status description suitable for future call diagnostics. */
const char *goat_extension_selection_status_string(goat_extension_selection_status status);
