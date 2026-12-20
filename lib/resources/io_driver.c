/** @file io_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native worker ownership separate from the thread waiting for I/O.
 */
#include "io_driver.h"

#include "lib/memory/allocate.h"

typedef struct {
    io_ticket_t *ticket;
    resource_control_t *control;
    io_driver_operation_t operation;
    int failure_status;
} io_job_t;

static void release_job(io_job_t *job, int status) {
    /* The result may be discarded, but the native lease and retained owner
       are always released once. VM teardown never drains this worker's batch. */
    finish_queued_io(job->ticket, status);
    resource_cleanup_batch_t cleanup = {0};
    release_resource_control(job->control, &cleanup);
    FREE(job);
    drain_resource_cleanup_batch(&cleanup);
}

static void *execute_job(void *opaque) {
    io_job_t *job = opaque;
    int status = job->failure_status;
    resource_operation_t lease = {0};
    if (begin_resource_operation(job->control, &lease)) {
        io_kind_t kind;
        size_t size;
        void *buffer = io_ticket_buffer(job->ticket, &size, &kind);
        status = job->operation(lease.payload, kind, buffer, size);
        end_resource_operation(&lease, NULL);
    }
    release_job(job, status);
    return NULL;
}

os_thread_status_t start_io_driver(os_thread_t **out,
                                   io_queue_t *queue,
                                   resource_control_t *control,
                                   io_driver_operation_t operation,
                                   int failure_status) {
    if (!out)
        return OS_THREAD_INVALID;
    *out = NULL;
    if (!queue || !control || !operation)
        return OS_THREAD_INVALID;
    io_ticket_t *ticket = start_queued_io(queue);
    if (!ticket)
        return OS_THREAD_BUSY;
    retain_resource_control(control);
    io_job_t *job = ALLOC(sizeof(*job));
    *job = (io_job_t){ticket, control, operation, failure_status};
    os_thread_status_t launched = create_os_thread(out, execute_job, job, 0);
    if (launched != OS_THREAD_OK)
        release_job(job, failure_status);
    return launched;
}
