/** @file resource_cleanup.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Preallocated cleanup tasks with independent synchronous batches.
 */
#include "resource_cleanup.h"

#include "lib/memory/allocate.h"

struct resource_cleanup_task_t {
    resource_cleanup_task_t *next;      /**< Private queue link. */
    void *payload;                      /**< Owned native state; lifetime ends in dispose. */
    resource_cleanup_close_t close;     /**< One potentially blocking attempt. */
    resource_cleanup_dispose_t dispose; /**< Unconditional payload cleanup. */
};

resource_cleanup_task_t *create_resource_cleanup_task(void *payload,
                                                      resource_cleanup_close_t close,
                                                      resource_cleanup_dispose_t dispose) {
    if (!close || !dispose)
        return NULL;
    resource_cleanup_task_t *task = ALLOC(sizeof(*task));
    *task = (resource_cleanup_task_t){NULL, payload, close, dispose};
    return task;
}

bool enqueue_resource_cleanup(resource_cleanup_batch_t *batch, resource_cleanup_task_t **owner) {
    if (!batch || !owner || !*owner)
        return false;
    resource_cleanup_task_t *task = *owner;
    *owner = NULL;
    task->next = NULL;
    if (batch->tail)
        batch->tail->next = task;
    else
        batch->head = task;
    batch->tail = task;
    return true;
}

resource_cleanup_batch_t take_resource_cleanup_batch(resource_cleanup_batch_t *batch) {
    if (!batch)
        return (resource_cleanup_batch_t){0};
    resource_cleanup_batch_t detached = *batch;
    *batch = (resource_cleanup_batch_t){0};
    return detached;
}

void drain_resource_cleanup_batch(resource_cleanup_batch_t *batch) {
    resource_cleanup_batch_t detached = take_resource_cleanup_batch(batch);
    while (detached.head) {
        resource_cleanup_task_t *task = detached.head;
        detached.head = task->next;
        (void)task->close(task->payload);
        task->dispose(task->payload);
        FREE(task);
    }
}
