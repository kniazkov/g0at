/** @file resource_control_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native lifetime, operation leases and concurrent close requests.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "lib/resources/resource_control.h"
#include "lib/threads/os_thread.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    atomic_int closed, disposed;
    int value;
} payload_t;

static int close_payload(void *data) {
    payload_t *p = data;
    assert(p->value == 42);
    assert(atomic_fetch_add(&p->closed, 1) == 0);
    return -17;
}

static void dispose_payload(void *data) {
    payload_t *p = data;
    assert(atomic_load(&p->closed) == 1);
    assert(atomic_fetch_add(&p->disposed, 1) == 0);
}

static resource_control_t *make_control(payload_t *p) {
    p->value = 42;
    resource_control_t *c = create_resource_control(p, close_payload, dispose_payload);
    assert(c);
    return c;
}

static void lifetime(void) {
    payload_t p = {0};
    assert(!create_resource_control(&p, NULL, dispose_payload));
    assert(!create_resource_control(&p, close_payload, NULL));
    resource_control_t *c = make_control(&p);
    resource_cleanup_batch_t b = {0};
    int status = 123;
    assert(!wait_resource_closed(c, &status) && status == 123);
    assert(!request_resource_close(c, NULL));
    retain_resource_control(c);
    release_resource_control(c, &b);
    assert(resource_control_state(c) == RESOURCE_OPEN && !b.head);
    size_t before = get_allocated_memory_size();
    release_resource_control(c, &b);
    assert(get_allocated_memory_size() == before);
    assert(b.head && !atomic_load(&p.closed) && !atomic_load(&p.disposed));
    drain_resource_cleanup_batch(&b);
    assert(atomic_load(&p.closed) == 1 && atomic_load(&p.disposed) == 1);
}

static void operation(void) {
    payload_t p = {0};
    resource_control_t *c = make_control(&p);
    resource_cleanup_batch_t b = {0};
    resource_operation_t op = {0};
    assert(begin_resource_operation(c, &op));
    assert(!begin_resource_operation(c, &op));
    release_resource_control(c, &b);
    assert(!b.head && !atomic_load(&p.closed));
    assert(op.payload == &p);
    ((payload_t *)op.payload)->value = 42;
    end_resource_operation(&op, &b);
    assert(!op.control && !op.payload && b.head && !atomic_load(&p.closed));
    end_resource_operation(&op, &b);
    drain_resource_cleanup_batch(&b);
    assert(atomic_load(&p.disposed) == 1);
}

typedef struct {
    resource_control_t *control;
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned ready;
    bool go;
    atomic_int winners, completed;
} race_t;

static void *closer(void *data) {
    race_t *r = data;
    assert(lock_os_mutex(r->mutex) == OS_THREAD_OK);
    ++r->ready;
    assert(broadcast_os_condition(r->changed) == OS_THREAD_OK);
    while (!r->go)
        assert(wait_os_condition(r->changed, r->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(r->mutex) == OS_THREAD_OK);
    resource_cleanup_batch_t b = {0};
    if (request_resource_close(r->control, &b))
        atomic_fetch_add(&r->winners, 1);
    drain_resource_cleanup_batch(&b);
    int status = 0;
    assert(wait_resource_closed(r->control, &status) && status == -17);
    atomic_fetch_add(&r->completed, 1);
    release_resource_control(r->control, &b);
    assert(!b.head);
    return NULL;
}

static void race(bool leased) {
    payload_t p = {0};
    resource_control_t *c = make_control(&p);
    race_t r = {.control = c};
    assert(create_os_mutex(&r.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&r.changed) == OS_THREAD_OK);
    resource_operation_t op = {0};
    if (leased)
        assert(begin_resource_operation(c, &op));
    os_thread_t *workers[2];
    for (unsigned i = 0; i < 2; ++i) {
        retain_resource_control(c);
        assert(create_os_thread(&workers[i], closer, &r, 0) == OS_THREAD_OK);
    }
    assert(lock_os_mutex(r.mutex) == OS_THREAD_OK);
    while (r.ready != 2)
        assert(wait_os_condition(r.changed, r.mutex) == OS_THREAD_OK);
    r.go = true;
    assert(broadcast_os_condition(r.changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(r.mutex) == OS_THREAD_OK);
    resource_cleanup_batch_t b = {0};
    if (leased) {
        /* Request from this thread as well: closing is published while the operation
           still holds the resource mutex. No callback can run before lease end. */
        if (request_resource_close(c, &b))
            atomic_fetch_add(&r.winners, 1);
        assert(resource_control_state(c) == RESOURCE_CLOSING);
        resource_operation_t rejected = {0};
        assert(!begin_resource_operation(c, &rejected));
        assert(!atomic_load(&p.closed) && !atomic_load(&r.completed));
        end_resource_operation(&op, &b);
    }
    drain_resource_cleanup_batch(&b);
    for (unsigned i = 0; i < 2; ++i) {
        assert(join_os_thread(workers[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(workers[i]) == OS_THREAD_OK);
    }
    assert(atomic_load(&r.winners) == 1 && atomic_load(&r.completed) == 2);
    assert(resource_control_state(c) == RESOURCE_CLOSED);
    assert(atomic_load(&p.closed) == 1 && !atomic_load(&p.disposed));
    assert(!request_resource_close(c, &b) && !b.head);
    resource_operation_t rejected = {0};
    assert(!begin_resource_operation(c, &rejected));
    int status = 0;
    assert(wait_resource_closed(c, &status) && status == -17);
    release_resource_control(c, &b);
    assert(atomic_load(&p.disposed) == 1);
    assert(destroy_os_condition(r.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(r.mutex) == OS_THREAD_OK);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t baseline = get_allocated_memory_size();
    if (!strcmp(argv[1], "lifetime"))
        lifetime();
    else if (!strcmp(argv[1], "operation"))
        operation();
    else {
        assert(!strcmp(argv[1], "race") || !strcmp(argv[1], "active_close"));
        for (unsigned i = 0; i < 100; ++i)
            race(!strcmp(argv[1], "active_close"));
    }
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
