/** @file resource_cleanup_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native ownership, failure and blocked-batch independence checks.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "lib/resources/resource_cleanup.h"
#include "lib/threads/os_thread.h"

#include <assert.h>
#include <string.h>

typedef struct {
    unsigned closed, disposed;
    int status;
    unsigned order[16], used;
} observation_t;

typedef struct {
    observation_t *observation;
    unsigned id;
    unsigned char *bytes;
    resource_cleanup_batch_t *arrivals;
    resource_cleanup_task_t *later;
} payload_t;

static int close_payload(void *data) {
    payload_t *payload = data;
    observation_t *o = payload->observation;
    assert(payload->bytes[0] == 42 && payload->bytes[1023] == 42);
    ++o->closed;
    assert(o->used < 16);
    o->order[o->used++] = payload->id * 2;
    if (payload->arrivals)
        assert(enqueue_resource_cleanup(payload->arrivals, &payload->later));
    return o->status;
}

static void dispose_payload(void *data) {
    payload_t *payload = data;
    observation_t *o = payload->observation;
    ++o->disposed;
    assert(o->used < 16);
    o->order[o->used++] = payload->id * 2 + 1;
    FREE(payload->bytes);
    FREE(payload);
}

static payload_t *make_payload(observation_t *o, unsigned id) {
    payload_t *p = CALLOC(sizeof(*p));
    p->observation = o;
    p->id = id;
    p->bytes = ALLOC(1024);
    memset(p->bytes, 42, 1024);
    return p;
}

static resource_cleanup_task_t *make_task(observation_t *o, unsigned id) {
    return create_resource_cleanup_task(make_payload(o, id), close_payload, dispose_payload);
}

static void ownership(void) {
    observation_t o = {0};
    /* The native record and buffer outlive this stand-in for a managed owner. */
    resource_cleanup_task_t **owner = ALLOC(sizeof(*owner));
    *owner = make_task(&o, 0);
    resource_cleanup_batch_t pending = {0};
    assert(!enqueue_resource_cleanup(NULL, owner) && *owner);
    assert(!enqueue_resource_cleanup(&pending, NULL));
    size_t before = get_allocated_memory_size();
    assert(enqueue_resource_cleanup(&pending, owner) && !*owner);
    assert(!enqueue_resource_cleanup(&pending, owner));
    assert(get_allocated_memory_size() == before && !o.closed && !o.disposed);
    FREE(owner);
    before = get_allocated_memory_size();
    resource_cleanup_batch_t detached = take_resource_cleanup_batch(&pending);
    assert(get_allocated_memory_size() == before && !o.closed && !o.disposed);
    assert(!pending.head && !pending.tail);
    drain_resource_cleanup_batch(&pending);
    assert(!o.closed);
    drain_resource_cleanup_batch(&detached);
    drain_resource_cleanup_batch(&detached);
    assert(o.closed == 1 && o.disposed == 1 && o.order[0] == 0 && o.order[1] == 1);
    assert(!detached.head && !detached.tail);
    drain_resource_cleanup_batch(NULL);
    detached = take_resource_cleanup_batch(NULL);
    assert(!detached.head && !detached.tail);
    /* Invalid callbacks do not transfer the payload or allocate a task. */
    payload_t *p = make_payload(&o, 1);
    before = get_allocated_memory_size();
    assert(!create_resource_cleanup_task(p, NULL, dispose_payload));
    assert(!create_resource_cleanup_task(p, close_payload, NULL));
    assert(get_allocated_memory_size() == before);
    dispose_payload(p);
}

static void errors(void) {
    observation_t o = {.status = -1};
    resource_cleanup_batch_t batch = {0};
    for (unsigned i = 0; i < 4; ++i) {
        resource_cleanup_task_t *task = make_task(&o, i);
        assert(enqueue_resource_cleanup(&batch, &task) && !task);
    }
    drain_resource_cleanup_batch(&batch);
    assert(o.closed == 4 && o.disposed == 4 && o.used == 8);
    for (unsigned i = 0; i < 8; ++i)
        assert(o.order[i] == i);
    drain_resource_cleanup_batch(&batch);
    assert(o.closed == 4 && o.disposed == 4);
}

static void arrivals(void) {
    observation_t o = {0};
    resource_cleanup_batch_t batch = {0};
    payload_t *p = make_payload(&o, 0);
    p->arrivals = &batch;
    p->later = make_task(&o, 1);
    resource_cleanup_task_t *first =
        create_resource_cleanup_task(p, close_payload, dispose_payload);
    assert(enqueue_resource_cleanup(&batch, &first));
    drain_resource_cleanup_batch(&batch);
    assert(o.closed == 1 && o.disposed == 1 && batch.head && batch.tail);
    drain_resource_cleanup_batch(&batch);
    assert(o.closed == 2 && o.disposed == 2 && !batch.head && !batch.tail);
    for (unsigned i = 0; i < 4; ++i)
        assert(o.order[i] == i);
}

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool entered, permitted, completed;
    unsigned closed, disposed;
    resource_cleanup_batch_t blocked;
} blocking_t;

static int blocking_close(void *data) {
    blocking_t *b = data;
    assert(lock_os_mutex(b->mutex) == OS_THREAD_OK);
    ++b->closed;
    b->entered = true;
    assert(signal_os_condition(b->changed) == OS_THREAD_OK);
    while (!b->permitted)
        assert(wait_os_condition(b->changed, b->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(b->mutex) == OS_THREAD_OK);
    return -1;
}

static void blocking_dispose(void *data) {
    blocking_t *b = data;
    assert(lock_os_mutex(b->mutex) == OS_THREAD_OK);
    ++b->disposed;
    assert(unlock_os_mutex(b->mutex) == OS_THREAD_OK);
}

static void *drainer(void *data) {
    blocking_t *b = data;
    drain_resource_cleanup_batch(&b->blocked);
    assert(lock_os_mutex(b->mutex) == OS_THREAD_OK);
    b->completed = true;
    assert(unlock_os_mutex(b->mutex) == OS_THREAD_OK);
    return NULL;
}

static void parallel(void) {
    blocking_t b = {0};
    assert(create_os_mutex(&b.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&b.changed) == OS_THREAD_OK);
    resource_cleanup_task_t *task =
        create_resource_cleanup_task(&b, blocking_close, blocking_dispose);
    assert(enqueue_resource_cleanup(&b.blocked, &task));
    os_thread_t *worker;
    assert(create_os_thread(&worker, drainer, &b, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(b.mutex) == OS_THREAD_OK);
    while (!b.entered)
        assert(wait_os_condition(b.changed, b.mutex) == OS_THREAD_OK);
    assert(!b.completed && b.closed == 1 && b.disposed == 0);
    assert(unlock_os_mutex(b.mutex) == OS_THREAD_OK);
    /* The blocked callback can only finish after this independent batch completes. */
    observation_t o = {0};
    resource_cleanup_batch_t independent = {0};
    task = make_task(&o, 0);
    assert(enqueue_resource_cleanup(&independent, &task));
    drain_resource_cleanup_batch(&independent);
    assert(o.closed == 1 && o.disposed == 1);
    assert(lock_os_mutex(b.mutex) == OS_THREAD_OK);
    assert(!b.completed && b.disposed == 0);
    b.permitted = true;
    assert(signal_os_condition(b.changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(b.mutex) == OS_THREAD_OK);
    assert(join_os_thread(worker, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(worker) == OS_THREAD_OK);
    assert(b.completed && b.closed == 1 && b.disposed == 1);
    assert(destroy_os_condition(b.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(b.mutex) == OS_THREAD_OK);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t baseline = get_allocated_memory_size();
    if (!strcmp(argv[1], "ownership"))
        ownership();
    else if (!strcmp(argv[1], "errors"))
        errors();
    else if (!strcmp(argv[1], "arrivals"))
        arrivals();
    else {
        assert(!strcmp(argv[1], "parallel"));
        parallel();
    }
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
