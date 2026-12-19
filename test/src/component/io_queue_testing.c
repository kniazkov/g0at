/** @file io_queue_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Ordered native driver/waiter fixtures for the private I/O FIFO.
 */
#include "lib/memory/allocate.h"
#include "lib/resources/io_queue.h"
#include "lib/threads/os_thread.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    io_ticket_t *ticket;
    os_mutex_t *gate;
    os_condition_t *ready;
    unsigned *arrived;
    bool completed;
    int status;
    bool distinct, seen;
} waiter_t;

static void observe_sleep(void *opaque) {
    waiter_t *w = opaque;
    assert(lock_os_mutex(w->gate) == OS_THREAD_OK);
    if (!w->distinct || !w->seen)
        ++*w->arrived;
    w->seen = true;
    assert(signal_os_condition(w->ready) == OS_THREAD_OK);
    assert(unlock_os_mutex(w->gate) == OS_THREAD_OK);
}

static void *waiter_main(void *opaque) {
    waiter_t *w = opaque;
    w->completed = wait_queued_io_observed(w->ticket, &w->status, observe_sleep, w);
    release_io_ticket(w->ticket);
    return NULL;
}

static void
await_sleeps(os_mutex_t *gate, os_condition_t *ready, const unsigned *count, unsigned expected) {
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (*count < expected)
        assert(wait_os_condition(ready, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
}

static void unrelated_wakeup(void) {
    io_queue_t *q = create_io_queue();
    assert(q);
    io_ticket_t *first = enqueue_io(q, IO_WRITE, NULL, 0);
    io_ticket_t *second = enqueue_io(q, IO_READ, NULL, 0);
    assert(first && second && start_queued_io(q) == first);
    os_mutex_t *gate;
    os_condition_t *ready;
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&ready) == OS_THREAD_OK);
    unsigned sleeps = 0;
    waiter_t client = {second, gate, ready, &sleeps, false, 99, false, false};
    os_thread_t *thread;
    assert(create_os_thread(&thread, waiter_main, &client, 0) == OS_THREAD_OK);
    await_sleeps(gate, ready, &sleeps, 1);
    assert(finish_queued_io(first, 1));
    release_io_ticket(first);
    /* Publication woke the other ticket, whose predicate remains false. */
    await_sleeps(gate, ready, &sleeps, 2);
    assert(start_queued_io(q) == second && finish_queued_io(second, 2));
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK && client.completed && client.status == 2);
    assert(destroy_os_thread(thread) == OS_THREAD_OK);
    assert(destroy_os_condition(ready) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    destroy_io_queue(q);
}

static void fifo(void) {
    io_queue_t *q = create_io_queue();
    assert(q);
    io_ticket_t *a = enqueue_io(q, IO_READ, NULL, 2), *b = enqueue_io(q, IO_FLUSH, NULL, 0);
    assert(a && b);
    assert(start_queued_io(q) == a && !start_queued_io(q));
    ((char *)io_ticket_buffer(a, NULL, NULL))[0] = 'x';
    assert(finish_queued_io(a, 0));
    assert(start_queued_io(q) == b && finish_queued_io(b, -7));
    assert(cancel_io_queue(q)); /* Neither published result can be replaced. */
    int result;
    assert(wait_queued_io(a, &result) && result == 0);
    assert(((char *)io_ticket_buffer(a, NULL, NULL))[0] == 'x');
    assert(wait_queued_io(b, &result) && result == -7);
    release_io_ticket(a);
    release_io_ticket(b);
    destroy_io_queue(q);
}

static void cancel_before_response(int late) {
    io_queue_t *q = create_io_queue();
    assert(q);
    unsigned char data[] = {10, 25, 91};
    io_ticket_t *a = enqueue_io(q, IO_WRITE, data, sizeof(data));
    io_ticket_t *b = enqueue_io(q, IO_READ, NULL, 1);
    io_ticket_t *c = enqueue_io(q, IO_FLUSH, NULL, 0);
    assert(a && b && c && start_queued_io(q) == a);
    data[1] = 0;

    os_mutex_t *gate;
    os_condition_t *ready;
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&ready) == OS_THREAD_OK);
    unsigned arrived = 0;
    waiter_t clients[] = {{a, gate, ready, &arrived, true, 99, true, false},
                          {b, gate, ready, &arrived, true, 99, true, false},
                          {c, gate, ready, &arrived, true, 99, true, false}};
    os_thread_t *threads[3];
    for (unsigned i = 0; i < 3; ++i)
        assert(create_os_thread(&threads[i], waiter_main, &clients[i], 0) == OS_THREAD_OK);
    await_sleeps(gate, ready, &arrived, 3);

    assert(cancel_io_queue(q) && !cancel_io_queue(q));
    assert(!enqueue_io(q, IO_READ, NULL, 1) && !start_queued_io(q));
    for (unsigned i = 0; i < 3; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
        assert(!clients[i].completed && clients[i].status == 99);
    }
    /* The driver alone still owns the copy, after all three clients left. */
    size_t size;
    io_kind_t kind;
    const unsigned char *buffer = io_ticket_buffer(a, &size, &kind);
    assert(size == sizeof(data) && kind == IO_WRITE && buffer[1] == 25);
    assert(!finish_queued_io(a, late));
    assert(!start_queued_io(q));
    assert(destroy_os_condition(ready) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    destroy_io_queue(q);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    fifo();
    unrelated_wakeup();
    cancel_before_response(0);
    cancel_before_response(-7);
    assert(get_allocated_memory_size() == before);
}
