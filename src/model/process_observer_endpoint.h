/** @file process_observer_endpoint.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native parent lifetime capability for a future completion dispatcher.
 */
#pragma once

#include "process.h"

typedef struct process_observer_endpoint_t process_observer_endpoint_t;

/** One retained endpoint capability, valid for precisely one live execution
 * epoch of the parent. No managed pointer is stored in this token. */
typedef struct {
    process_observer_endpoint_t *endpoint;
    uint64_t epoch;
} process_observer_endpoint_ref_t;

/** Owns a native borrow and (only after successful lock) the parent model lock.
 * Never copy a live token; release on every path. */
typedef struct {
    process_observer_endpoint_ref_t ref;
    process_t *parent;
    bool model_locked;
} process_observer_borrow_t;

/** Optional synchronization-construction fault seams, not retained. */
typedef struct {
    os_thread_status_t (*create_mutex)(os_mutex_t **);
    os_thread_status_t (*create_condition)(os_condition_t **);
} process_observer_endpoint_platform_t;

/** Under the parent model lock, retain the current execution epoch.
 * A parent without live execution yields an empty token, not a new epoch.
 * False means a required native endpoint could not be created. */
bool prepare_process_observer_endpoint(process_t *parent,
                                       process_observer_endpoint_ref_t *ref,
                                       const process_observer_endpoint_platform_t *platform);
void release_process_observer_endpoint(process_observer_endpoint_ref_t *ref);

/** Roll back a newly created, never exposed endpoint after failed start.
 * Parent model lock held; no waiting and no other retained token allowed. */
void discard_unshared_process_observer_endpoint(process_t *parent);

/** Reserve a temporary native borrow under the short endpoint lock. Does not
 * acquire the parent model mutex. An empty, stale or closed token fails. */
bool begin_process_observer_borrow(const process_observer_endpoint_ref_t *ref,
                                   process_observer_borrow_t *borrow);

/** Lock the pinned parent's model only after the endpoint lock was released.
 * Recheck execution, epoch and stop admission. NULL means no live recipient;
 * the caller must still release the borrow, even on failure. */
process_t *lock_process_observer_parent(process_observer_borrow_t *borrow);

/** Release the model lock first, then the native borrow and its retained ref. */
void release_process_observer_borrow(process_observer_borrow_t *borrow);

/** The last program thread seals this execution epoch under the model lock.
 * Nonwaiting: an existing borrow may still be waiting for that very lock. */
void seal_process_observer_epoch(process_t *parent);

/** Permanently close during teardown. Must run outside the model lock, before
 * freeing any managed resources; waits only for already admitted native borrows. */
void destroy_process_observer_endpoint(process_t *parent);

/** Native teardown observation for deterministic coordination; never waits
 * on a model mutex. The caller owns a retained endpoint reference. */
void wait_process_observer_endpoint_closed(const process_observer_endpoint_ref_t *ref);
