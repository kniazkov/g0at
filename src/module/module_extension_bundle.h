/** @file module_extension_bundle.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Lazy owned extraction of one verified extension profile, without OS loading.
 */
#pragma once
#include "lib/files/file_system.h"
#include "module_extension.h"

typedef struct goat_extension_bundle goat_extension_bundle;
typedef struct goat_extension_lease goat_extension_lease;

typedef enum {
    GOAT_BUNDLE_OK,
    GOAT_BUNDLE_ARGUMENT,
    GOAT_BUNDLE_SELECTION,
    GOAT_BUNDLE_DENIED,
    GOAT_BUNDLE_CANCELLED,
    GOAT_BUNDLE_FILESYSTEM,
    GOAT_BUNDLE_SNAPSHOT,
    GOAT_BUNDLE_SYNC,
    GOAT_BUNDLE_BUSY,
    GOAT_BUNDLE_CLEANUP
} goat_extension_bundle_status;

/** Initialize with {0}; clear before releasing. entry, filesystem.path and
 * cleanup.path are owned. Original failure is retained separately from a
 * failed rollback/last-owner cleanup, which never permits partial publication. */
typedef struct {
    goat_extension_bundle_status status;
    goat_extension_selection_status selection;
    zip_status_t zip;
    char *entry;
    fs_error_t filesystem, cleanup;
} goat_extension_bundle_error;

void goat_extension_bundle_clear_error(goat_extension_bundle_error *error);
const char *goat_extension_bundle_status_string(goat_extension_bundle_status status);

/** Optional cooperative cancellation callback. Called under the bundle lock
 * before extraction, before each file and before writing chunks. file_index is
 * SIZE_MAX before creating a directory, 0 for the primary library and 1..N for
 * dependencies; written is that file's current byte offset. Return false to
 * cancel and remove partial output. It must not reenter this bundle. The ZIP
 * visitor may finish traversing remaining compressed bytes without writing.
 */
typedef bool (*goat_extension_bundle_continue)(size_t file_index, size_t written, void *context);

/** Create one allocation-only owner for a verified module/group. Selection is
 * repeated from the caller's real host/support facts; no files are created or
 * libraries loaded. The container must remain alive until destroy succeeds.
 * Use independent owners for independent module deliveries, even equal hashes.
 * The parent is a trusted, existing caller-owned directory (UTF-8), captured
 * as an absolute path; its hierarchy must remain stable while using this owner.
 * This is not a sandbox against arbitrary same-user filesystem modifications.
 */
goat_extension_bundle_status
goat_extension_bundle_create(const goat_module_container *container,
                             const char *group,
                             const goat_native_environment *environment,
                             const goat_extension_abi_support *supported,
                             size_t support_count,
                             const char *parent,
                             goat_extension_bundle **out,
                             goat_extension_bundle_error *error);

/** Acquire a lease only on explicit allowed=true. Denial never creates, opens,
 * or cleans files, even if the owner has an existing bundle. First allowed
 * request extracts only the selected primary/dependencies from the immutable
 * snapshot; paths become visible only after every file has been closed and the
 * directory identity checked. Concurrent acquisitions are serialized; live
 * leases share the same complete directory. On failure *out is NULL; a failed
 * rollback leaves an owned cleanup obligation for the next allowed acquisition
 * or destroy. No OS loader call, runtime policy, initializer or VM integration.
 */
goat_extension_bundle_status goat_extension_bundle_acquire(goat_extension_bundle *bundle,
                                                           bool allowed,
                                                           goat_extension_bundle_continue proceed,
                                                           void *context,
                                                           goat_extension_lease **out,
                                                           goat_extension_bundle_error *error);

/** Borrow the absolute directory and primary library paths until this lease is
 * released. Keep the lease for the whole future loader/receiver use. No concurrent
 * release of the same lease; independent leases can be used on separate threads. */
const char *goat_extension_lease_directory(const goat_extension_lease *lease);
const char *goat_extension_lease_primary(const goat_extension_lease *lease);
/** Borrow the exact immutable delivery identity and host selection facts.
 * These are not interchangeable with another same-name/hash container. */
const goat_module_container *goat_extension_lease_container(const goat_extension_lease *lease);
const goat_native_environment *goat_extension_lease_environment(const goat_extension_lease *lease);
/** Borrow the exact selected variant declaration from this live lease. */
const yyjson_val *goat_extension_lease_variant(const goat_extension_lease *lease);
/** Check the captured owned directory identity. Does not mutate or load. */
bool goat_extension_lease_matches_directory(const goat_extension_lease *lease, fs_error_t *error);

/** Release exactly one lease, setting *lease=NULL when consumed. The last owner
 * removes only the matching owned directory (after users have stopped using it).
 * Failure to remove is reported and leaves a cleanup obligation on the owner.
 * No operation on NULL. Caller must serialize operations on the lease variable. */
goat_extension_bundle_status goat_extension_lease_release(goat_extension_lease **lease,
                                                          goat_extension_bundle_error *error);

/** No concurrent callers. Fails BUSY with outstanding leases. A failed cleanup
 * preserves *bundle for retry and never deletes a replacement root. On success
 * frees the cache and clears *bundle. No operation on NULL. */
goat_extension_bundle_status goat_extension_bundle_destroy(goat_extension_bundle **bundle,
                                                           goat_extension_bundle_error *error);

/** Explicitly abandon an irrecoverable cleanup obligation, only after a failed
 * cleanup and with no active leases or concurrent callers. Does not delete or
 * inspect any path. On success frees *bundle, clears it and transfers the
 * residual pathname to *residual (free with FREE). That name may now refer to
 * an unrelated directory or nothing; it is diagnostic evidence, not authority
 * to delete it. Trusted caller must handle remediation. Failure clears residual
 * and preserves owner. Normal cleanup must use destroy, not this operation. */
goat_extension_bundle_status
goat_extension_bundle_abandon_failed_cleanup(goat_extension_bundle **bundle,
                                             char **residual,
                                             goat_extension_bundle_error *error);
