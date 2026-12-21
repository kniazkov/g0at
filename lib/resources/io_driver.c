/** @file io_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native worker ownership separate from the thread waiting for I/O.
 */
#include "io_driver.h"

#include "lib/memory/allocate.h"

#include <stdlib.h>

typedef struct {
    io_ticket_t *ticket;
    resource_control_t *control;
    io_driver_operation_t operation;
    int failure_status;
    io_queue_t *owned_queue;
    void (*settled)(void *);
    void *settled_data;
} io_job_t;

static void release_job(io_job_t *job, int status) {
    /* The result may be discarded, but the native lease and retained owner
       are always released once. VM teardown never drains this worker's batch. */
    finish_queued_io(job->ticket, status);
    resource_cleanup_batch_t cleanup = {0};
    release_resource_control(job->control, &cleanup);
    io_queue_t *owned_queue = job->owned_queue;
    void (*settled)(void *) = job->settled;
    void *settled_data = job->settled_data;
    FREE(job);
    drain_resource_cleanup_batch(&cleanup);
    destroy_io_queue(owned_queue);
    if (settled)
        settled(settled_data);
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
    *job = (io_job_t){.ticket = ticket,
                      .control = control,
                      .operation = operation,
                      .failure_status = failure_status};
    os_thread_status_t launched = create_os_thread(out, execute_job, job, 0);
    if (launched != OS_THREAD_OK)
        release_job(job, failure_status);
    return launched;
}

os_thread_status_t start_detached_io_driver(io_queue_t *queue,
                                            resource_control_t *control,
                                            io_driver_operation_t operation,
                                            int failure_status,
                                            void (*settled)(void *),
                                            void *settled_data) {
    if (!queue || !control || !operation)
        return OS_THREAD_INVALID;
    io_ticket_t *ticket = start_queued_io(queue);
    if (!ticket)
        return OS_THREAD_BUSY;
    retain_io_queue(queue);
    retain_resource_control(control);
    io_job_t *job = ALLOC(sizeof(*job));
    *job = (io_job_t){ticket, control, operation, failure_status, queue, settled, settled_data};
    os_thread_status_t launched = start_detached_os_thread(execute_job, job);
    if (launched != OS_THREAD_OK) {
        job->settled = NULL;
        release_job(job, failure_status);
    }
    return launched;
}

struct io_supervisor_t {
    size_t owners;
    os_mutex_t *lifetime;
    os_condition_t *idle;
    io_queue_t *queue;
    resource_control_t *control;
    io_driver_operation_t operation;
    int failure_status;
};

typedef struct {
    io_supervisor_t *supervisor;
    io_ticket_t *first;
} io_supervisor_worker_t;

static void require_thread_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

io_supervisor_t *create_io_supervisor(resource_control_t *control,
                                      io_driver_operation_t operation,
                                      int failure_status) {
    if (!control || !operation)
        return NULL;
    io_queue_t *queue = create_io_queue();
    if (!queue)
        return NULL;
    io_supervisor_t *supervisor = CALLOC(sizeof(*supervisor));
    if (create_os_mutex(&supervisor->lifetime) != OS_THREAD_OK
        || create_os_condition(&supervisor->idle) != OS_THREAD_OK) {
        require_thread_ok(destroy_os_condition(supervisor->idle));
        require_thread_ok(destroy_os_mutex(supervisor->lifetime));
        destroy_io_queue(queue);
        FREE(supervisor);
        return NULL;
    }
    supervisor->owners = 1;
    supervisor->queue = queue;
    supervisor->control = control;
    supervisor->operation = operation;
    supervisor->failure_status = failure_status;
    retain_resource_control(control);
    return supervisor;
}

void close_io_supervisor(io_supervisor_t *supervisor) {
    (void)cancel_io_queue(supervisor->queue);
}

void close_io_supervisor_with_resource_owner(io_supervisor_t *supervisor,
                                             resource_control_t *control) {
    close_io_supervisor(supervisor);
    if (io_queue_has_active(supervisor->queue))
        return;
    /* Admission is closed, so a worker can only be retiring. Hand the last
       native resource reference back to ordinary model cleanup immediately. */
    require_thread_ok(lock_os_mutex(supervisor->lifetime));
    bool release = supervisor->control == control;
    if (release)
        supervisor->control = NULL;
    require_thread_ok(unlock_os_mutex(supervisor->lifetime));
    if (release)
        release_resource_control(control, NULL);
}

void retain_io_supervisor(io_supervisor_t *supervisor) {
    require_thread_ok(lock_os_mutex(supervisor->lifetime));
    ++supervisor->owners;
    require_thread_ok(unlock_os_mutex(supervisor->lifetime));
}

void release_io_supervisor(io_supervisor_t *supervisor) {
    require_thread_ok(lock_os_mutex(supervisor->lifetime));
    size_t owners = --supervisor->owners;
    if (owners == 1)
        require_thread_ok(broadcast_os_condition(supervisor->idle));
    require_thread_ok(unlock_os_mutex(supervisor->lifetime));
    if (owners)
        return;
    require_thread_ok(destroy_os_condition(supervisor->idle));
    require_thread_ok(destroy_os_mutex(supervisor->lifetime));
    resource_cleanup_batch_t batch = {0};
    if (supervisor->control)
        release_resource_control(supervisor->control, &batch);
    destroy_io_queue(supervisor->queue);
    FREE(supervisor);
    drain_resource_cleanup_batch(&batch);
}

void wait_io_supervisor_idle(io_supervisor_t *supervisor) {
    require_thread_ok(lock_os_mutex(supervisor->lifetime));
    while (supervisor->owners > 1)
        require_thread_ok(wait_os_condition(supervisor->idle, supervisor->lifetime));
    require_thread_ok(unlock_os_mutex(supervisor->lifetime));
}

void settle_completed_io_supervisor(io_supervisor_t *supervisor) {
    if (!io_queue_has_work(supervisor->queue))
        wait_io_supervisor_idle(supervisor);
}

static void *run_supervisor(void *opaque) {
    io_supervisor_worker_t *worker = opaque;
    io_supervisor_t *supervisor = worker->supervisor;
    io_ticket_t *ticket = worker->first;
    FREE(worker);
    do {
        int status = supervisor->failure_status;
        resource_operation_t lease = {0};
        if (begin_resource_operation(supervisor->control, &lease)) {
            size_t size;
            io_kind_t kind;
            void *buffer = io_ticket_buffer(ticket, &size, &kind);
            status = supervisor->operation(lease.payload, kind, buffer, size);
            end_resource_operation(&lease, NULL);
        }
        finish_queued_io(ticket, status);
        /* Producers also attempt to claim the head. This covers publication
           while the old worker sees an empty queue, without a second lock. */
        ticket = start_queued_io(supervisor->queue);
    } while (ticket);
    release_io_supervisor(supervisor);
    return NULL;
}

io_ticket_t *
submit_supervised_io(io_supervisor_t *supervisor, io_kind_t kind, const void *buffer, size_t size) {
    return submit_owned_supervised_io(supervisor, kind, buffer, size, NULL);
}

io_ticket_t *submit_owned_supervised_io(io_supervisor_t *supervisor,
                                        io_kind_t kind,
                                        const void *buffer,
                                        size_t size,
                                        void (*dispose)(void *)) {
    io_ticket_t *caller = enqueue_owned_io(supervisor->queue, kind, buffer, size, dispose);
    if (!caller)
        return NULL;
    io_ticket_t *ticket;
    while ((ticket = start_queued_io(supervisor->queue))) {
        io_supervisor_worker_t *worker = ALLOC(sizeof(*worker));
        *worker = (io_supervisor_worker_t){supervisor, ticket};
        retain_io_supervisor(supervisor);
        if (start_detached_os_thread(run_supervisor, worker) == OS_THREAD_OK)
            break;
        /* Report launch failure, then try any still pending successor. Never
           run native I/O synchronously in the submitting thread. */
        FREE(worker);
        finish_queued_io(ticket, supervisor->failure_status);
        release_io_supervisor(supervisor);
    }
    return caller;
}
