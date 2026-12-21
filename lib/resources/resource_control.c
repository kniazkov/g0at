/** @file resource_control.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native references, operation leases and atomic close ownership.
 */
#include "resource_control.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

struct resource_control_t {
    atomic_size_t references; /**< Owners, active leases, and queued-task reference. */
    atomic_int state;         /**< Publication of close ownership and its immutable result. */
    os_mutex_t *mutex;        /**< Serializes operations and the close callback. */
    os_mutex_t *handoff;      /**< Short lock; never spans resource callbacks. */
    bool active;
    resource_cleanup_batch_t deferred_close;
    os_condition_t *changed;            /**< Notifies close completion. */
    resource_control_t *lower;          /**< Strong native dependency, fixed at construction. */
    void *payload;                      /**< Owned native state. */
    resource_cleanup_close_t close;     /**< One attempt; no model callbacks. */
    resource_cleanup_dispose_t dispose; /**< Nonblocking native memory disposal. */
    resource_cleanup_task_t *task;      /**< Reserved until the first close request. */
    resource_cleanup_close_t flush;     /**< Native callback supplied by the winning claim. */
    int flush_status;
    int result; /**< Written under mutex before publishing CLOSED. */
};

static void checked(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

resource_state_t resource_control_state(const resource_control_t *control) {
    return (resource_state_t)atomic_load_explicit(&control->state, memory_order_acquire);
}

void retain_resource_control(resource_control_t *control) {
    size_t count = atomic_load_explicit(&control->references, memory_order_relaxed);
    do {
        if (!count || count == SIZE_MAX)
            abort();
    } while (!atomic_compare_exchange_weak_explicit(&control->references,
                                                    &count,
                                                    count + 1,
                                                    memory_order_relaxed,
                                                    memory_order_relaxed));
}

static int perform_close(void *data) {
    resource_control_t *control = data;
    checked(lock_os_mutex(control->mutex));
    if (control->flush)
        control->flush_status = control->flush(control->payload);
    control->result = control->close(control->payload);
    if (control->lower) {
        resource_cleanup_batch_t cascade = {0};
        resource_control_t *lower = control->lower;
        control->lower = NULL;
        /* Always close the dependency, even after an unsuccessful wrapper flush.
           Only the successful claimant drains it; never wait on another batch. */
        request_resource_close(lower, &cascade);
        release_resource_control(lower, &cascade);
        checked(unlock_os_mutex(control->mutex));
        drain_resource_cleanup_batch(&cascade);
        checked(lock_os_mutex(control->mutex));
    }
    atomic_store_explicit(&control->state, RESOURCE_CLOSED, memory_order_release);
    checked(broadcast_os_condition(control->changed));
    checked(unlock_os_mutex(control->mutex));
    return control->result;
}

static void finish_task(void *data) {
    /* The task's reference survives the callback and all waiter notifications. */
    release_resource_control(data, NULL);
}

resource_control_t *create_resource_control(void *payload,
                                            resource_cleanup_close_t close,
                                            resource_cleanup_dispose_t dispose) {
    if (!close || !dispose)
        return NULL;
    resource_control_t *control = CALLOC(sizeof(*control));
    if (create_os_mutex(&control->mutex) != OS_THREAD_OK
        || create_os_condition(&control->changed) != OS_THREAD_OK
        || create_os_mutex(&control->handoff) != OS_THREAD_OK) {
        destroy_os_mutex(control->handoff);
        destroy_os_condition(control->changed);
        destroy_os_mutex(control->mutex);
        FREE(control);
        return NULL;
    }
    atomic_init(&control->references, 1);
    atomic_init(&control->state, RESOURCE_OPEN);
    control->payload = payload;
    control->close = close;
    control->dispose = dispose;
    control->task = create_resource_cleanup_task(control, perform_close, finish_task);
    return control;
}

resource_control_t *create_layered_resource_control(void *payload,
                                                    resource_cleanup_close_t flush,
                                                    resource_cleanup_dispose_t dispose,
                                                    resource_control_t *lower) {
    if (!lower)
        return NULL;
    resource_control_t *control = create_resource_control(payload, flush, dispose);
    if (control) {
        retain_resource_control(lower);
        control->lower = lower;
    }
    return control;
}

bool request_resource_close(resource_control_t *control, resource_cleanup_batch_t *batch) {
    return request_resource_close_with_flush(control, batch, NULL);
}

bool request_resource_close_with_flush(resource_control_t *control,
                                       resource_cleanup_batch_t *batch,
                                       resource_cleanup_close_t flush) {
    if (!batch)
        return false;
    int expected = RESOURCE_OPEN;
    if (!atomic_compare_exchange_strong_explicit(&control->state,
                                                 &expected,
                                                 RESOURCE_CLOSING,
                                                 memory_order_acq_rel,
                                                 memory_order_acquire))
        return false;
    control->flush = flush;
    /* Caller still owns a reference; the winning task now needs its own. */
    retain_resource_control(control);
    if (!enqueue_resource_cleanup(batch, &control->task))
        abort();
    return true;
}

bool defer_active_resource_close(resource_control_t *control,
                                 resource_cleanup_batch_t *idle_batch,
                                 resource_cleanup_close_t flush) {
    checked(lock_os_mutex(control->handoff));
    resource_cleanup_batch_t *owner = control->active ? &control->deferred_close : idle_batch;
    bool claimed = request_resource_close_with_flush(control, owner, flush);
    checked(unlock_os_mutex(control->handoff));
    return claimed;
}

int resource_close_flush_status(const resource_control_t *control) {
    return control->flush_status;
}

void release_resource_control(resource_control_t *control, resource_cleanup_batch_t *batch) {
    size_t count = atomic_fetch_sub_explicit(&control->references, 1, memory_order_acq_rel);
    if (!count)
        abort();
    if (count != 1)
        return;
    resource_state_t state = resource_control_state(control);
    if (state == RESOURCE_OPEN) {
        /* No external owners remain. Transfer sole ownership to the reserved task;
           no other valid client can race this private zero-to-one transition. */
        atomic_store_explicit(&control->references, 1, memory_order_relaxed);
        atomic_store_explicit(&control->state, RESOURCE_CLOSING, memory_order_release);
        if (!enqueue_resource_cleanup(batch, &control->task))
            abort();
        return;
    }
    if (state != RESOURCE_CLOSED)
        abort(); /* A queued/running close must hold its own reference. */
    control->dispose(control->payload);
    checked(destroy_os_mutex(control->handoff));
    checked(destroy_os_condition(control->changed));
    checked(destroy_os_mutex(control->mutex));
    FREE(control);
}

bool wait_resource_closed(resource_control_t *control, int *status) {
    if (resource_control_state(control) == RESOURCE_OPEN)
        return false;
    checked(lock_os_mutex(control->mutex));
    while (resource_control_state(control) != RESOURCE_CLOSED)
        checked(wait_os_condition(control->changed, control->mutex));
    if (status)
        *status = control->result;
    checked(unlock_os_mutex(control->mutex));
    return true;
}

bool begin_resource_operation(resource_control_t *control, resource_operation_t *operation) {
    if (!operation || operation->control || operation->payload
        || resource_control_state(control) != RESOURCE_OPEN)
        return false;
    checked(lock_os_mutex(control->mutex));
    checked(lock_os_mutex(control->handoff));
    if (resource_control_state(control) != RESOURCE_OPEN) {
        checked(unlock_os_mutex(control->handoff));
        checked(unlock_os_mutex(control->mutex));
        return false;
    }
    retain_resource_control(control);
    *operation = (resource_operation_t){control, control->payload};
    control->active = true;
    checked(unlock_os_mutex(control->handoff));
    return true;
}

void end_resource_operation(resource_operation_t *operation, resource_cleanup_batch_t *batch) {
    if (!operation || !operation->control)
        return;
    resource_control_t *control = operation->control;
    *operation = (resource_operation_t){0};
    checked(lock_os_mutex(control->handoff));
    control->active = false;
    resource_cleanup_batch_t deferred = take_resource_cleanup_batch(&control->deferred_close);
    checked(unlock_os_mutex(control->handoff));
    checked(unlock_os_mutex(control->mutex));
    /* No lock spans a disposer, and the lease owns control through this handoff. */
    drain_resource_cleanup_batch(&deferred);
    release_resource_control(control, batch);
}
