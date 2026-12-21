/** @file resource_control.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared native resource lifetime and one-time deferred close arbitration.
 */
#pragma once
#include "resource_cleanup.h"

typedef struct resource_control_t resource_control_t;

/** @brief Closing rejects new operations even before the close callback starts. */
typedef enum {
    RESOURCE_OPEN,
    RESOURCE_CLOSING,
    RESOURCE_CLOSED
} resource_state_t;

/** @brief Zero-initialize; unique operation lease, never copy or access after end.
 * Begin/end must run on the same OS thread. The lease owns an additional reference
 * and holds the resource mutex throughout access to payload, including blocking I/O.
 */
typedef struct {
    resource_control_t *control; /**< Owned reference while the operation is active. */
    void *payload;               /**< Accessible only during the operation. */
} resource_operation_t;

/** @brief Create with one owner reference and reserve the cleanup task before acquiring I/O.
 * Both callbacks are required. NULL means synchronization setup/argument failure;
 * caller retains payload on failure. ALLOC failure remains fatal. On success the
 * record owns payload. close may block but must return normally; dispose must only
 * reclaim native state, without blocking I/O, output or model callbacks. Payload
 * must tolerate unsuccessful resource acquisition and contain no borrowed Goat values.
 */
resource_control_t *create_resource_control(void *payload,
                                            resource_cleanup_close_t close,
                                            resource_cleanup_dispose_t dispose);
/** Create a wrapper over an already owned lower control. On success it pins lower
 * until its own close: attempt flush, then request lower close regardless of status.
 * The winning request drains the lower task. Existing close claims keep their batch.
 * Dependencies point only to existing controls and cannot be reassigned. */
resource_control_t *create_layered_resource_control(void *payload,
                                                    resource_cleanup_close_t flush,
                                                    resource_cleanup_dispose_t dispose,
                                                    resource_control_t *lower);
/** @brief Retain while already owning a reference; cannot resurrect a released pointer. */
void retain_resource_control(resource_control_t *control);
/** @brief Drop one owner/lease reference. The last open reference enqueues close without I/O.
 * batch must be caller-owned/serialized and non-NULL if close can be scheduled.
 * A last closed reference frees native state; dispose must therefore be nonblocking.
 * Consumes this reference: caller must not use the pointer unless another is owned.
 */
void release_resource_control(resource_control_t *control, resource_cleanup_batch_t *batch);
/** @brief Atomically claim close and enqueue the preallocated task into the winner's batch.
 * Requires an owned reference and a serialized batch. True means this caller queued
 * the task, not that close finished. False means already closing/closed (or NULL batch).
 * Other requests never enqueue another task or wait. The task pins the control record.
 */
bool request_resource_close(resource_control_t *control, resource_cleanup_batch_t *batch);
/** As request_resource_close, with an optional native flush before closing. The task
 * runs both callbacks under the resource mutex even if the flush fails. */
bool request_resource_close_with_flush(resource_control_t *control,
                                       resource_cleanup_batch_t *batch,
                                       resource_cleanup_close_t flush);
/** Requires a retained control and a completed wait_resource_closed call. */
/** Claim close without waiting for a running lease. At idle, add it to the
 * caller batch as usual; an active lease adopts it before releasing ownership. */
bool defer_active_resource_close(resource_control_t *control,
                                 resource_cleanup_batch_t *idle_batch,
                                 resource_cleanup_close_t flush);

int resource_close_flush_status(const resource_control_t *control);
/** @brief Consistent state snapshot; requires an owned reference. */
resource_state_t resource_control_state(const resource_control_t *control);
/** @brief Wait for scheduled close; false if still open, without changing status.
 * Requires an owned reference. Returns the original close status after completion.
 * Must run outside model/resource locks; another executor must drain the winning
 * batch. Waiting on one's own undrained batch would deadlock. May wait indefinitely.
 */
bool wait_resource_closed(resource_control_t *control, int *status);
/** @brief Start a serialized operation if open; false leaves the empty lease unchanged.
 * Caller owns a reference throughout this call. Potentially waits for a previous
 * operation: call only outside execution/other resource locks. Rechecks state after
 * acquiring the mutex. Recursive operations on the same control are not supported.
 */
bool begin_resource_operation(resource_control_t *control, resource_operation_t *operation);
/** @brief End a lease on its owning OS thread, clearing it before dropping its reference.
 * May schedule automatic close in batch if the last open reference disappears.
 * Empty leases are harmless. Does not execute close or wait for its completion.
 */
void end_resource_operation(resource_operation_t *operation, resource_cleanup_batch_t *batch);
