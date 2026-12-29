/** @file process_completion_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Staged start, final publication, and ownership across native waiters.
 */
#include "lib/memory/allocate.h"
#include "lib/process/process_completion.h"
#include "lib/threads/os_thread.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

static void start(process_completion_t *record) {
    uint64_t ticket = reserve_process_start(record);
    assert(ticket && resolve_process_start(record, ticket, true));
    assert(get_process_completion_state(record) == PROCESS_RUNNING);
    assert(!reserve_process_start(record) && !resolve_process_start(record, ticket, false));
}

static void check_outcome(process_outcome_t actual, process_outcome_t expected) {
    assert(actual.kind == expected.kind && actual.code == expected.code);
}

static void check_start(void) {
    process_completion_t *record = create_process_completion();
    assert(record && get_process_completion_state(record) == PROCESS_CREATED);
    process_finisher_t finish = {0};
    process_outcome_t normal = {PROCESS_RETURNED, 0};
    assert(!claim_process_completion(record, normal, &finish) && !finish.record);
    assert(!publish_process_completion(&finish));
    assert(!read_process_completion(record, NULL));

    uint64_t failed = reserve_process_start(record);
    assert(failed && !reserve_process_start(record));
    assert(get_process_completion_state(record) == PROCESS_CREATED);
    assert(!resolve_process_start(record, failed + 1, true));
    assert(resolve_process_start(record, failed, false));
    uint64_t fresh = reserve_process_start(record);
    assert(fresh && fresh != failed && !resolve_process_start(record, failed, true));
    assert(resolve_process_start(record, fresh, true));
    assert(claim_process_completion(record, normal, &finish));
    assert(get_process_completion_state(record) == PROCESS_FINISHING);
    assert(!read_process_completion(record, NULL) && !reserve_process_start(record));
    assert(publish_process_completion(&finish) && !finish.record);
    assert(!publish_process_completion(&finish) && !reserve_process_start(record));
    assert(get_process_completion_state(record) == PROCESS_FINISHED);
    process_outcome_t visible;
    assert(read_process_completion(record, &visible));
    check_outcome(visible, normal);
    release_process_completion(record);
}

static void check_permutation(const unsigned order[4]) {
    process_completion_t *records[] = {create_process_completion(), create_process_completion()};
    assert(records[0] && records[1]);
    process_finisher_t winner[2] = {0};
    const process_outcome_t outcomes[] = {{PROCESS_RETURNED, 0},
                                          {PROCESS_UNCAUGHT_EXCEPTION, 1},
                                          {PROCESS_EXPLICIT_EXIT, 7},
                                          {PROCESS_STOPPED, 42}};
    for (unsigned j = 0; j < 2; ++j)
        start(records[j]);
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 2; ++j) {
            unsigned index = order[j ? 3 - i : i];
            process_finisher_t loser = {0};
            assert(claim_process_completion(records[j], outcomes[index], i ? &loser : &winner[j])
                   == !i);
            assert(!publish_process_completion(&loser));
            assert(!read_process_completion(records[j], NULL));
        }
    }
    assert(publish_process_completion(&winner[1]));
    assert(!read_process_completion(records[0], NULL));
    assert(publish_process_completion(&winner[0]));
    for (unsigned j = 0; j < 2; ++j) {
        process_waiter_t late = register_process_waiter(records[j]);
        release_process_completion(records[j]);
        check_outcome(wait_process_completion(&late), outcomes[order[j ? 3 : 0]]);
        assert(!late.record);
    }
}

static void check_orders(unsigned order[4], unsigned used, unsigned depth) {
    if (depth == 4) {
        check_permutation(order);
        return;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (!(used & (1u << i))) {
            order[depth] = i;
            check_orders(order, used | (1u << i), depth + 1);
        }
    }
}

enum {
    WAITER_COUNT = 4
};

typedef struct {
    process_completion_t *record;
    os_mutex_t *mutex;
    os_condition_t *ready;
    unsigned arrived;
} wait_fixture_t;

typedef struct {
    wait_fixture_t *fixture;
    process_outcome_t result;
} waiter_task_t;

static void *read_in_thread(void *argument) {
    waiter_task_t *task = argument;
    wait_fixture_t *fixture = task->fixture;
    process_waiter_t waiter = register_process_waiter(fixture->record);
    assert(lock_os_mutex(fixture->mutex) == OS_THREAD_OK);
    ++fixture->arrived;
    assert(signal_os_condition(fixture->ready) == OS_THREAD_OK);
    assert(unlock_os_mutex(fixture->mutex) == OS_THREAD_OK);
    task->result = wait_process_completion(&waiter);
    return NULL;
}

static void check_waiters(void) {
    wait_fixture_t fixture = {.record = create_process_completion()};
    assert(fixture.record);
    assert(create_os_mutex(&fixture.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&fixture.ready) == OS_THREAD_OK);
    start(fixture.record);
    process_waiter_t cancelled = register_process_waiter(fixture.record);
    unregister_process_waiter(&cancelled);
    unregister_process_waiter(&cancelled);

    os_thread_t *threads[WAITER_COUNT];
    waiter_task_t tasks[WAITER_COUNT] = {0};
    process_outcome_t expected = {PROCESS_EXPLICIT_EXIT, 7};
    process_finisher_t finisher = {0};
    assert(claim_process_completion(fixture.record, expected, &finisher));
    for (unsigned i = 0; i < WAITER_COUNT; ++i) {
        tasks[i].fixture = &fixture;
        assert(create_os_thread(&threads[i], read_in_thread, &tasks[i], 0) == OS_THREAD_OK);
    }
    assert(lock_os_mutex(fixture.mutex) == OS_THREAD_OK);
    while (fixture.arrived != WAITER_COUNT)
        assert(wait_os_condition(fixture.ready, fixture.mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(fixture.mutex) == OS_THREAD_OK);

    /* Registration records an opaque ID, not a VM pointer. Nothing is delivered early. */
    assert(!read_process_completion(fixture.record, NULL));
    assert(!register_process_observer(fixture.record, 0));
    assert(register_process_observer(fixture.record, 4));
    assert(!withdraw_process_observer(fixture.record, 7));
    assert(withdraw_process_observer(fixture.record, 4));
    assert(register_process_observer(fixture.record, 9));
    assert(!register_process_observer(fixture.record, 10));
    assert(!take_process_observer(fixture.record));
    assert(publish_process_completion(&finisher));
    assert(take_process_observer(fixture.record) == 9);
    assert(!take_process_observer(fixture.record) && !register_process_observer(fixture.record, 9));
    process_waiter_t late = register_process_waiter(fixture.record);
    release_process_completion(fixture.record);
    check_outcome(wait_process_completion(&late), expected);

    for (unsigned i = 0; i < WAITER_COUNT; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
        check_outcome(tasks[i].result, expected);
    }
    assert(destroy_os_condition(fixture.ready) == OS_THREAD_OK);
    assert(destroy_os_mutex(fixture.mutex) == OS_THREAD_OK);
}

typedef struct {
    process_completion_t *record;
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned arrived, decided, winners;
    bool race, publish;
    process_outcome_t winner;
} race_fixture_t;

typedef struct {
    race_fixture_t *fixture;
    process_outcome_t proposal;
} contender_t;

static void *contend(void *argument) {
    contender_t *task = argument;
    race_fixture_t *f = task->fixture;
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
    ++f->arrived;
    assert(broadcast_os_condition(f->changed) == OS_THREAD_OK);
    while (!f->race)
        assert(wait_os_condition(f->changed, f->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);

    process_finisher_t finisher = {0};
    bool won = claim_process_completion(f->record, task->proposal, &finisher);
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
    if (won) {
        ++f->winners;
        f->winner = task->proposal;
    }
    ++f->decided;
    assert(broadcast_os_condition(f->changed) == OS_THREAD_OK);
    while (!f->publish)
        assert(wait_os_condition(f->changed, f->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
    assert(publish_process_completion(&finisher) == won);
    return NULL;
}

static void check_concurrent_claims(void) {
    race_fixture_t f = {.record = create_process_completion()};
    assert(f.record);
    assert(create_os_mutex(&f.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&f.changed) == OS_THREAD_OK);
    start(f.record);
    contender_t proposals[] = {{&f, {PROCESS_RETURNED, 0}},
                               {&f, {PROCESS_UNCAUGHT_EXCEPTION, 1}},
                               {&f, {PROCESS_EXPLICIT_EXIT, 7}},
                               {&f, {PROCESS_STOPPED, 42}}};
    os_thread_t *threads[4];
    for (unsigned i = 0; i < 4; ++i)
        assert(create_os_thread(&threads[i], contend, &proposals[i], 0) == OS_THREAD_OK);
    assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
    while (f.arrived != 4)
        assert(wait_os_condition(f.changed, f.mutex) == OS_THREAD_OK);
    f.race = true;
    assert(broadcast_os_condition(f.changed) == OS_THREAD_OK);
    while (f.decided != 4)
        assert(wait_os_condition(f.changed, f.mutex) == OS_THREAD_OK);
    assert(f.winners == 1 && !read_process_completion(f.record, NULL));
    process_waiter_t waiter = register_process_waiter(f.record);
    /* The VM/child-native owner may go away before publication; tickets retain the record. */
    release_process_completion(f.record);
    f.publish = true;
    assert(broadcast_os_condition(f.changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
    check_outcome(wait_process_completion(&waiter), f.winner);
    for (unsigned i = 0; i < 4; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(f.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(f.mutex) == OS_THREAD_OK);
}

static void check_prepublication_observer(void) {
    process_completion_t *record = create_process_completion();
    assert(record && register_process_observer(record, 13));
    assert(!claim_pending_process_observer(record));
    start(record);
    assert(!claim_pending_process_observer(record));
    process_finisher_t finish = {0};
    process_outcome_t expected = {PROCESS_STOPPED, 42};
    assert(claim_process_completion(record, expected, &finish));
    process_waiter_t waiter = register_process_waiter(record);
    assert(claim_pending_process_observer(record) == 13);
    /* Taking the event reserves ownership, not publication. No second owner
       or new token can be inserted while the parent registers its worker. */
    assert(!claim_pending_process_observer(record) && !register_process_observer(record, 99)
           && !withdraw_process_observer(record, 13) && !take_process_observer(record)
           && !read_process_completion(record, NULL)
           && get_process_completion_state(record) == PROCESS_FINISHING);
    assert(publish_process_completion(&finish));
    check_outcome(wait_process_completion(&waiter), expected);
    assert(!take_process_observer(record) && !claim_pending_process_observer(record));
    release_process_completion(record);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    unsigned order[4];
    check_start();
    check_orders(order, 0, 0);
    check_waiters();
    check_concurrent_claims();
    check_prepublication_observer();
    assert(get_allocated_memory_size() == before);
    return 0;
}
