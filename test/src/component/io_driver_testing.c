/** @file io_driver_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real local channel verifies native worker and resource ownership.
 */
#include "lib/memory/allocate.h"
#include "lib/process/process_channel.h"
#include "lib/resources/io_driver.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    uintptr_t endpoint;
    os_mutex_t *gate;
    os_condition_t *entered;
    unsigned calls, closes, disposals;
    bool settled;
} payload_t;

static int read_channel(void *opaque, io_kind_t kind, void *buffer, size_t size) {
    payload_t *data = opaque;
    assert(kind == IO_READ && size == 1);
    assert(lock_os_mutex(data->gate) == OS_THREAD_OK);
    ++data->calls;
    assert(signal_os_condition(data->entered) == OS_THREAD_OK);
    assert(unlock_os_mutex(data->gate) == OS_THREAD_OK);
    return read_process_channel(data->endpoint, buffer, size, child_deadline_after(10000));
}

static int close_source(void *opaque) {
    payload_t *data = opaque;
    ++data->closes;
    close_process_channel(data->endpoint);
    return 0;
}

static void dispose_source(void *opaque) {
    ++((payload_t *)opaque)->disposals;
}

static void worker_settled(void *opaque) {
    payload_t *data = opaque;
    assert(lock_os_mutex(data->gate) == OS_THREAD_OK);
    data->settled = true;
    assert(signal_os_condition(data->entered) == OS_THREAD_OK);
    assert(unlock_os_mutex(data->gate) == OS_THREAD_OK);
}

static void check(bool cancel, bool detached) {
    uintptr_t channel[2];
    assert(create_process_channel(channel));
    payload_t data = {.endpoint = channel[0]};
    assert(create_os_mutex(&data.gate) == OS_THREAD_OK);
    assert(create_os_condition(&data.entered) == OS_THREAD_OK);
    resource_control_t *control = create_resource_control(&data, close_source, dispose_source);
    io_queue_t *queue = create_io_queue();
    assert(queue && control);
    io_ticket_t *first = enqueue_io(queue, IO_READ, NULL, 1);
    io_ticket_t *second = cancel ? enqueue_io(queue, IO_READ, NULL, 1) : NULL;
    os_thread_t *driver;
    assert(first);
    if (detached)
        assert(start_detached_io_driver(queue, control, read_channel, -1, worker_settled, &data)
               == OS_THREAD_OK);
    else
        assert(start_io_driver(&driver, queue, control, read_channel, -1) == OS_THREAD_OK);
    assert(lock_os_mutex(data.gate) == OS_THREAD_OK);
    while (!data.calls)
        assert(wait_os_condition(data.entered, data.gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(data.gate) == OS_THREAD_OK);

    resource_cleanup_batch_t cleanup = {0};
    if (cancel) {
        /* No peer byte exists until after both ticket owners are gone. */
        assert(second && cancel_io_queue(queue));
        assert(!wait_queued_io(first, NULL) && !wait_queued_io(second, NULL));
        release_io_ticket(first);
        release_io_ticket(second);
        release_resource_control(control, &cleanup);
        drain_resource_cleanup_batch(&cleanup);
        if (detached)
            destroy_io_queue(queue); /* Native worker is now the only owner. */
    }
    const char byte = 'K';
    assert(write_process_channel(channel[1], &byte, 1, child_deadline_after(10000)) == CHANNEL_OK);
    if (detached) {
        assert(lock_os_mutex(data.gate) == OS_THREAD_OK);
        while (!data.settled)
            assert(wait_os_condition(data.entered, data.gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(data.gate) == OS_THREAD_OK);
    } else {
        assert(join_os_thread(driver, NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(driver) == OS_THREAD_OK);
    }
    if (!cancel) {
        int status;
        assert(wait_queued_io(first, &status) && status == CHANNEL_OK);
        assert(*(char *)io_ticket_buffer(first, NULL, NULL) == byte);
        release_io_ticket(first);
        assert(!data.closes && request_resource_close(control, &cleanup));
        drain_resource_cleanup_batch(&cleanup);
        assert(wait_resource_closed(control, &status) && status == 0);
        release_resource_control(control, &cleanup);
    }
    assert(data.calls == 1 && data.closes == 1 && data.disposals == 1);
    if (!detached)
        destroy_io_queue(queue);
    close_process_channel(channel[1]);
    assert(destroy_os_condition(data.entered) == OS_THREAD_OK);
    assert(destroy_os_mutex(data.gate) == OS_THREAD_OK);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    check(false, false);
    check(true, false);
    check(true, true);
    assert(get_allocated_memory_size() == before);
}
