/** @file exit_flush_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Deterministic two-output deadline and detached ownership tests.
 */
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/process/exit_flush.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool hold_before, hold_after, hold_dispose;
    unsigned entered, calls, dispose_entered, disposed;
    exit_flush_result_t result;
} receiver_t;

static atomic_uint_fast64_t tick;
static os_thread_t *threads[8];
static unsigned count;
static bool reject_next;

static uint64_t fake_now(void) {
    return atomic_load(&tick);
}

static os_thread_status_t launch(os_thread_function_t run, void *argument) {
    if (reject_next) {
        reject_next = false;
        return OS_THREAD_ERROR;
    }
    assert(count < sizeof(threads) / sizeof(*threads));
    return create_os_thread(&threads[count++], run, argument, 0);
}

static exit_flush_t *prepare(void) {
    exit_flush_platform_t platform = {fake_now, launch};
    exit_flush_t *flush = arm_exit_flush(&platform);
    assert(flush);
    return flush;
}

static void join_lanes(void) {
    for (unsigned i = 0; i < count; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
    }
    count = 0;
}

static void set_time(uint64_t now, exit_flush_t *flush) {
    assert(now >= fake_now());
    atomic_store(&tick, now);
    notify_exit_flush_clock_changed(flush);
}

static void init(receiver_t *r, exit_flush_result_t outcome, bool before, bool after) {
    *r = (receiver_t){.hold_before = before, .hold_after = after, .result = outcome};
    assert(create_os_mutex(&r->mutex) == OS_THREAD_OK);
    assert(create_os_condition(&r->changed) == OS_THREAD_OK);
}

static void rendezvous(receiver_t *r, const unsigned *counter) {
    lock_os_mutex(r->mutex);
    while (!*counter)
        assert(wait_os_condition(r->changed, r->mutex) == OS_THREAD_OK);
    unlock_os_mutex(r->mutex);
}

static void unblock(receiver_t *r) {
    lock_os_mutex(r->mutex);
    r->hold_before = r->hold_after = r->hold_dispose = false;
    broadcast_os_condition(r->changed);
    unlock_os_mutex(r->mutex);
}

static exit_flush_result_t write_receiver(void *native, const exit_flush_gate_t *gate) {
    receiver_t *r = native;
    lock_os_mutex(r->mutex);
    ++r->entered;
    broadcast_os_condition(r->changed);
    // The first barrier models a queued operation still acquiring its backend lease.
    while (r->hold_before)
        assert(wait_os_condition(r->changed, r->mutex) == OS_THREAD_OK);
    if (!admit_exit_flush_io(gate)) {
        unlock_os_mutex(r->mutex);
        return EXIT_FLUSH_TIMEOUT;
    }
    ++r->calls;
    broadcast_os_condition(r->changed);
    // The second barrier models an already-admitted blocking native call.
    while (r->hold_after)
        assert(wait_os_condition(r->changed, r->mutex) == OS_THREAD_OK);
    unlock_os_mutex(r->mutex);
    return r->result;
}

static void dispose_receiver(void *native) {
    receiver_t *r = native;
    lock_os_mutex(r->mutex);
    ++r->dispose_entered;
    broadcast_os_condition(r->changed);
    while (r->hold_dispose)
        assert(wait_os_condition(r->changed, r->mutex) == OS_THREAD_OK);
    ++r->disposed;
    broadcast_os_condition(r->changed);
    unlock_os_mutex(r->mutex);
}

static exit_flush_receiver_t endpoint(receiver_t *r) {
    return (exit_flush_receiver_t){write_receiver, dispose_receiver, r};
}

static void teardown(receiver_t *r, unsigned entered, unsigned calls, unsigned disposed) {
    assert(r->entered == entered && r->calls == calls && r->disposed == disposed);
    assert(destroy_os_condition(r->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(r->mutex) == OS_THREAD_OK);
}

static void expect(exit_flush_t *flush, exit_flush_result_t a, exit_flush_result_t b) {
    exit_flush_result_t results[2];
    wait_exit_flush(flush, results);
    assert(results[0] == a && results[1] == b);
}

static void fast_and_failures(void) {
    exit_flush_t *flush = prepare();
    receiver_t a, b;
    init(&a, EXIT_FLUSH_CLOSED, false, false);
    init(&b, EXIT_FLUSH_ERROR, false, false);
    exit_flush_receiver_t receivers[] = {endpoint(&a), endpoint(&b)};
    assert(dispatch_exit_flush(flush, fake_now(), receivers) == 3);
    expect(flush, EXIT_FLUSH_CLOSED, EXIT_FLUSH_ERROR);
    assert(!dispatch_exit_flush(flush, fake_now(), receivers));
    release_exit_flush(flush);
    join_lanes();
    teardown(&a, 1, 1, 1);
    teardown(&b, 1, 1, 1);

    reject_next = true;
    flush = prepare();
    init(&a, EXIT_FLUSH_OK, false, false);
    init(&b, EXIT_FLUSH_OK, false, false);
    assert(dispatch_exit_flush(flush, fake_now(), receivers) == 2);
    expect(flush, EXIT_FLUSH_UNAVAILABLE, EXIT_FLUSH_OK);
    release_exit_flush(flush);
    join_lanes();
    teardown(&a, 0, 0, 0);
    teardown(&b, 1, 1, 1);
}

/* A completed outcome is not a completed disposal, even without a timeout.
 * Hold both real lanes at the disposer boundary to make that schedule explicit. */
static void successful_outcomes_before_disposal(void) {
    exit_flush_t *flush = prepare();
    receiver_t a, b;
    init(&a, EXIT_FLUSH_OK, false, false);
    init(&b, EXIT_FLUSH_OK, false, false);
    a.hold_dispose = b.hold_dispose = true;
    exit_flush_receiver_t receivers[] = {endpoint(&a), endpoint(&b)};
    assert(dispatch_exit_flush(flush, fake_now(), receivers) == 3);
    expect(flush, EXIT_FLUSH_OK, EXIT_FLUSH_OK);
    rendezvous(&a, &a.dispose_entered);
    rendezvous(&b, &b.dispose_entered);
    assert(release_exit_flush(flush));
    assert(!a.disposed && !b.disposed);
    unblock(&a);
    unblock(&b);
    join_lanes();
    teardown(&a, 1, 1, 1);
    teardown(&b, 1, 1, 1);
}

static void one_blocked(void) {
    exit_flush_t *flush = prepare();
    receiver_t blocked, fast;
    init(&blocked, EXIT_FLUSH_OK, false, true);
    init(&fast, EXIT_FLUSH_OK, false, false);
    exit_flush_receiver_t receivers[] = {endpoint(&blocked), endpoint(&fast)};
    uint64_t accepted = fake_now();
    assert(dispatch_exit_flush(flush, accepted, receivers) == 3);
    rendezvous(&blocked, &blocked.calls);
    set_time(accepted + 999, flush);
    // Independent output publishes while the other receiver remains in the native call.
    rendezvous(&fast, &fast.disposed);
    set_time(accepted + 1000, flush);
    expect(flush, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_OK);
    assert(release_exit_flush(flush));
    unblock(&blocked);
    join_lanes();
    teardown(&blocked, 1, 1, 1);
    teardown(&fast, 1, 1, 1);
}

static void queued_and_late_error(void) {
    exit_flush_t *flush = prepare();
    receiver_t queued, late;
    init(&queued, EXIT_FLUSH_OK, true, false);
    init(&late, EXIT_FLUSH_ERROR, false, true);
    exit_flush_receiver_t receivers[] = {endpoint(&queued), endpoint(&late)};
    uint64_t accepted = fake_now();
    assert(dispatch_exit_flush(flush, accepted, receivers) == 3);
    rendezvous(&queued, &queued.entered);
    rendezvous(&late, &late.calls);
    set_time(accepted + 1000, flush);
    expect(flush, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_TIMEOUT);
    unblock(&queued);
    unblock(&late);
    rendezvous(&queued, &queued.disposed);
    rendezvous(&late, &late.disposed);
    expect(flush, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_TIMEOUT);
    release_exit_flush(flush);
    join_lanes();
    teardown(&queued, 1, 0, 1);
    teardown(&late, 1, 1, 1);
}

static void independent_batches(void) {
    exit_flush_t *first = prepare(), *second = prepare();
    receiver_t a, b;
    init(&a, EXIT_FLUSH_OK, false, true);
    init(&b, EXIT_FLUSH_OK, false, true);
    exit_flush_receiver_t receiver_a[2] = {endpoint(&a)};
    exit_flush_receiver_t receiver_b[2] = {endpoint(&b)};
    uint64_t start = fake_now();
    assert(dispatch_exit_flush(first, start, receiver_a) == 1);
    rendezvous(&a, &a.calls);
    set_time(start + 600, first);
    assert(dispatch_exit_flush(second, start + 600, receiver_b) == 1);
    rendezvous(&b, &b.calls);
    set_time(start + 1000, first);
    expect(first, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_ABSENT);
    release_exit_flush(first);
    unblock(&b);
    expect(second, EXIT_FLUSH_OK, EXIT_FLUSH_ABSENT);
    release_exit_flush(second);
    unblock(&a);
    join_lanes();
    teardown(&a, 1, 1, 1);
    teardown(&b, 1, 1, 1);
}

static void expired_before_dispatch(void) {
    exit_flush_t *flush = prepare();
    receiver_t a;
    init(&a, EXIT_FLUSH_OK, false, false);
    exit_flush_receiver_t receivers[2] = {endpoint(&a)};
    assert(!dispatch_exit_flush(flush, fake_now() - 1000, receivers));
    expect(flush, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_ABSENT);
    release_exit_flush(flush);
    join_lanes();
    teardown(&a, 0, 0, 0);

    assert(!release_exit_flush(prepare()));
    join_lanes();
}

static void native_timer(void) {
    exit_flush_t *flush = arm_exit_flush(NULL);
    assert(flush);
    receiver_t a;
    init(&a, EXIT_FLUSH_OK, false, true);
    exit_flush_receiver_t receivers[2] = {endpoint(&a)};
    uint64_t accepted = child_monotonic_ms();
    assert(dispatch_exit_flush(flush, accepted, receivers) == 1);
    expect(flush, EXIT_FLUSH_TIMEOUT, EXIT_FLUSH_ABSENT);
    assert(child_monotonic_ms() >= accepted + 1000);
    release_exit_flush(flush);
    unblock(&a);
    rendezvous(&a, &a.disposed);
    // The detached OS launcher can finish releasing the batch after notification.
    assert(a.disposed == 1);
    assert(destroy_os_condition(a.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(a.mutex) == OS_THREAD_OK);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    atomic_init(&tick, 10000);
    fast_and_failures();
    successful_outcomes_before_disposal();
    one_blocked();
    queued_and_late_error();
    independent_batches();
    expired_before_dispatch();
    assert(get_allocated_memory_size() == before);
    native_timer();
    return 0;
}
