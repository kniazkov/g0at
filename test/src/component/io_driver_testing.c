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
    payload_t *data = opaque;
    assert(lock_os_mutex(data->gate) == OS_THREAD_OK);
    ++data->disposals;
    assert(signal_os_condition(data->entered) == OS_THREAD_OK);
    assert(unlock_os_mutex(data->gate) == OS_THREAD_OK);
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

static void wait_calls(payload_t *data, unsigned count) {
    assert(lock_os_mutex(data->gate) == OS_THREAD_OK);
    while (data->calls < count)
        assert(wait_os_condition(data->entered, data->gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(data->gate) == OS_THREAD_OK);
}

static io_supervisor_t *create_supervised_source(payload_t *data, uintptr_t *peer) {
    uintptr_t channel[2];
    assert(create_process_channel(channel));
    data->endpoint = channel[0];
    *peer = channel[1];
    assert(create_os_mutex(&data->gate) == OS_THREAD_OK);
    assert(create_os_condition(&data->entered) == OS_THREAD_OK);
    resource_control_t *control = create_resource_control(data, close_source, dispose_source);
    io_supervisor_t *supervisor = create_io_supervisor(control, read_channel, -1);
    assert(supervisor);
    resource_cleanup_batch_t cleanup = {0};
    release_resource_control(control, &cleanup);
    assert(!data->disposals);
    return supervisor;
}

static void provide(uintptr_t peer, const char *bytes, size_t count) {
    assert(write_process_channel(peer, bytes, count, child_deadline_after(10000)) == CHANNEL_OK);
}

static void check_result(io_ticket_t *ticket, char expected) {
    int status;
    assert(wait_queued_io(ticket, &status) && status == CHANNEL_OK);
    assert(*(char *)io_ticket_buffer(ticket, NULL, NULL) == expected);
    release_io_ticket(ticket);
}

static void await_disposal(payload_t *data, unsigned calls) {
    assert(lock_os_mutex(data->gate) == OS_THREAD_OK);
    while (!data->disposals)
        assert(wait_os_condition(data->entered, data->gate) == OS_THREAD_OK);
    assert(data->disposals == 1 && data->closes == 1 && data->calls == calls);
    assert(unlock_os_mutex(data->gate) == OS_THREAD_OK);
    assert(destroy_os_condition(data->entered) == OS_THREAD_OK);
    assert(destroy_os_mutex(data->gate) == OS_THREAD_OK);
}

static void check_supervised_fifo(void) {
    payload_t a = {0}, b = {0};
    uintptr_t peer_a, peer_b;
    io_supervisor_t *sa = create_supervised_source(&a, &peer_a);
    io_supervisor_t *sb = create_supervised_source(&b, &peer_b);
    io_ticket_t *first = submit_supervised_io(sa, IO_READ, NULL, 1);
    wait_calls(&a, 1);
    io_ticket_t *cancelled = submit_supervised_io(sa, IO_READ, NULL, 1);
    io_ticket_t *second = submit_supervised_io(sa, IO_READ, NULL, 1);
    io_ticket_t *third = submit_supervised_io(sa, IO_READ, NULL, 1);
    assert(cancel_io_ticket(cancelled) && !wait_queued_io(cancelled, NULL));
    release_io_ticket(cancelled);

    io_ticket_t *independent = submit_supervised_io(sb, IO_READ, NULL, 1);
    provide(peer_b, "Z", 1);
    check_result(independent, 'Z');
    close_io_supervisor(sb);
    release_io_supervisor(sb);
    await_disposal(&b, 1);
    close_process_channel(peer_b);

    provide(peer_a, "ABC", 3);
    check_result(first, 'A');
    check_result(second, 'B');
    check_result(third, 'C');

    first = submit_supervised_io(sa, IO_READ, NULL, 1);
    wait_calls(&a, 4);
    second = submit_supervised_io(sa, IO_READ, NULL, 1);
    close_io_supervisor(sa);
    assert(!submit_supervised_io(sa, IO_READ, NULL, 1));
    assert(!wait_queued_io(first, NULL) && !wait_queued_io(second, NULL));
    release_io_ticket(first);
    release_io_ticket(second);
    release_io_supervisor(sa);
    assert(lock_os_mutex(a.gate) == OS_THREAD_OK);
    assert(!a.disposals);
    assert(unlock_os_mutex(a.gate) == OS_THREAD_OK);
    provide(peer_a, "L", 1);
    await_disposal(&a, 4);
    close_process_channel(peer_a);
}

static void check_idle_owner_handoff(void) {
    uintptr_t channel[2];
    assert(create_process_channel(channel));
    payload_t data = {.endpoint = channel[0]};
    assert(create_os_mutex(&data.gate) == OS_THREAD_OK);
    assert(create_os_condition(&data.entered) == OS_THREAD_OK);
    resource_control_t *control = create_resource_control(&data, close_source, dispose_source);
    io_supervisor_t *supervisor = create_io_supervisor(control, read_channel, -1);
    assert(supervisor);
    io_ticket_t *ticket = submit_supervised_io(supervisor, IO_READ, NULL, 1);
    wait_calls(&data, 1);
    provide(channel[1], "I", 1);
    check_result(ticket, 'I');

    /* Keep an extra native owner alive as if a completed worker were still
       retiring. Ordinary stream release must still close synchronously. */
    retain_io_supervisor(supervisor);
    close_io_supervisor_with_resource_owner(supervisor, control);
    resource_cleanup_batch_t batch = {0};
    release_resource_control(control, &batch);
    drain_resource_cleanup_batch(&batch);
    assert(data.disposals == 1 && data.closes == 1);
    assert(!submit_supervised_io(supervisor, IO_READ, NULL, 1));
    release_io_supervisor(supervisor);
    wait_io_supervisor_idle(supervisor);
    release_io_supervisor(supervisor);
    await_disposal(&data, 1);
    close_process_channel(channel[1]);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    check(false, false);
    check(true, false);
    check(true, true);
    assert(get_allocated_memory_size() == before);
    check_supervised_fifo();
    check_idle_owner_handoff();
}
