/** @file resource_cleanup.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native ownership transfer for deferred external-resource cleanup.
 */
#pragma once
#include <stdbool.h>

/** @brief Opaque, uniquely owned, preallocated cleanup obligation. */
typedef struct resource_cleanup_task_t resource_cleanup_task_t;
/** @brief Attempt close once; return normally. Its status is intentionally discarded. */
typedef int (*resource_cleanup_close_t)(void *payload);
/** @brief Free native state after close, even on failure; must return normally. */
typedef void (*resource_cleanup_dispose_t)(void *payload);

/** @brief Initialize with {0}. Owns its tasks; never shallow-copy or edit the links.
 * The caller serializes access to a batch and each task-owner slot. Distinct batches
 * can run concurrently. This utility has no locks, worker, GC or model dependencies.
 */
typedef struct {
    resource_cleanup_task_t *head; /**< First pending task. */
    resource_cleanup_task_t *tail; /**< Last pending task. */
} resource_cleanup_batch_t;

/** @brief Reserve a task before acquiring/publishing the external resource.
 * On success transfers native payload ownership to the task. Both callbacks are
 * required; invalid callbacks return NULL without taking payload ownership.
 * Allocation failure uses the fatal ALLOC policy. The payload must contain no
 * borrowed managed objects. Initialize it to tolerate failed resource acquisition.
 * The owner must eventually enqueue/drain even when acquisition fails. A task and
 * its slot are unique: aliases are not additional owners and must not be enqueued.
 */
resource_cleanup_task_t *create_resource_cleanup_task(void *payload,
                                                      resource_cleanup_close_t close,
                                                      resource_cleanup_dispose_t dispose);

/** @brief Transfer *owner into batch, clearing the slot, without allocation or callbacks.
 * NULL arguments or an empty owner return false without mutation. Caller provides
 * exclusive access to both batch and owner slot; this is not an atomic operation.
 */
bool enqueue_resource_cleanup(resource_cleanup_batch_t *batch, resource_cleanup_task_t **owner);

/** @brief Move the entire batch out and reset it to empty, without callbacks/allocation.
 * The returned value owns the detached tasks. NULL yields an empty batch.
 */
resource_cleanup_batch_t take_resource_cleanup_batch(resource_cleanup_batch_t *batch);

/** @brief Synchronously close/dispose the tasks present at entry in FIFO order.
 * Detaches the batch first; later arrivals belong to a separate batch and are not
 * consumed by this call. A second drain of an empty batch is harmless. The caller
 * must finish graph mutation, publish roots and release execution/resource locks
 * before invoking this potentially blocking function. No such protocol is inferred
 * or performed here. Close errors cause neither retry nor diagnostics; dispose and
 * subsequent tasks still run. Callbacks cannot unwind/longjmp or reenter the model.
 * After detachment, a producer may reuse the emptied batch only via an externally
 * synchronized handoff; concurrent enqueue during detachment is not supported.
 */
void drain_resource_cleanup_batch(resource_cleanup_batch_t *batch);
