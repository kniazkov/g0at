/** @file test_process_control.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Deterministic native child terminal winners, notification and lifetime.
 */
#include "test_process_control.h"

#include "lib/process/process_registry.h"
#include "model/process_control.h"
#include "model/thread.h"
#include "test_macro.h"

#include <stdlib.h>

typedef struct {
    process_t *target;
    process_registry_t *registry;
    process_registration_t root, member;
    process_completion_t *completion;
    process_control_t *control;
    bool initial_retired;
} fixture_t;

static os_thread_status_t fail_output_lane(os_thread_function_t function, void *argument) {
    return OS_THREAD_ERROR;
}

static bool prepare(fixture_t *fixture) {
    fixture->target = create_process();
    fixture->registry = create_process_registry(&fixture->root);
    fixture->completion = create_process_completion();
    ASSERT(fixture->target && fixture->registry && fixture->completion);
    uint64_t ticket = reserve_process_start(fixture->completion);
    ASSERT(ticket && reserve_process_registration(&fixture->root, &fixture->member));
    fixture->control = prepare_process_control(fixture->completion, NULL);
    ASSERT(fixture->control
           && request_controlled_process_stop(fixture->control, 9) == PROCESS_CONTROL_NOT_ADMITTED);
    ASSERT(commit_process_registration(&fixture->member));
    process_execution_enter(fixture->target);
    ASSERT(configure_process_host_registration(fixture->target, &fixture->member));
    admit_process_control(fixture->control, fixture->target);
    /* The test exercises the actual exit arbiter, not the unrelated physical
       flush path. An unavailable output lane is already a supported case. */
    exit_flush_platform_t platform = {.launch = fail_output_lane};
    ASSERT(configure_native_vm_exit_platform(fixture->target, &platform));
    process_execution_leave(fixture->target);
    ASSERT(resolve_process_start(fixture->completion, ticket, true));
    return true;
}

static bool finish(fixture_t *fixture, process_outcome_t fallback, process_outcome_t expected) {
    process_outcome_t winner = {0};
    process_finisher_t finisher = {0};
    finish_process_control(fixture->control, fallback, &winner, &finisher);
    ASSERT(winner.kind == expected.kind && winner.code == expected.code);
    ASSERT(fixture->target->terminal_control == NULL);
    ASSERT(get_process_completion_state(fixture->completion) == PROCESS_FINISHING
           && !read_process_completion(fixture->completion, NULL));
    ASSERT(request_controlled_process_stop(fixture->control, 99) == PROCESS_CONTROL_TERMINAL);
    destroy_process(fixture->target);
    fixture->target = NULL;
    /* Late requests cannot dereference a destroyed VM. */
    ASSERT(request_controlled_process_stop(fixture->control, 12) == PROCESS_CONTROL_TERMINAL);
    ASSERT(publish_process_completion(&finisher) && !publish_process_completion(&finisher));
    ASSERT(read_process_completion(fixture->completion, &winner) && winner.kind == expected.kind
           && winner.code == expected.code);
    ASSERT(retire_process_registration(&fixture->member, winner.code));
    if (!fixture->initial_retired)
        ASSERT(retire_process_registration(&fixture->root, 0));
    ASSERT(wait_process_registry(fixture->registry) == 0);
    destroy_process_registry(fixture->registry);
    release_process_control(fixture->control);
    release_process_completion(fixture->completion);
    return true;
}

typedef struct {
    process_control_t *control;
    uint8_t code;
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool returned;
    process_control_stop_result_t result;
} request_t;

static void *request_stop(void *opaque) {
    request_t *request = opaque;
    request->result = request_controlled_process_stop(request->control, request->code);
    if (lock_os_mutex(request->mutex) != OS_THREAD_OK)
        abort();
    request->returned = true;
    if (signal_os_condition(request->changed) != OS_THREAD_OK
        || unlock_os_mutex(request->mutex) != OS_THREAD_OK)
        abort();
    return NULL;
}

/** Hold the actual target model mutex throughout admission and completion of
 * the caller. A blocking implementation would deadlock this fixture; the
 * native lane can only notify after the controller releases the model lock. */
static bool accept_under_target_lock(fixture_t *fixture, uint8_t code) {
    request_t request = {.control = fixture->control, .code = code};
    ASSERT(os_mutex_depth(fixture->target->execution_mutex) == 1);
    ASSERT(create_os_mutex(&request.mutex) == OS_THREAD_OK
           && create_os_condition(&request.changed) == OS_THREAD_OK);
    ASSERT(lock_os_mutex(request.mutex) == OS_THREAD_OK);
    os_thread_t *caller = NULL;
    ASSERT(create_os_thread(&caller, request_stop, &request, 0) == OS_THREAD_OK);
    while (!request.returned)
        ASSERT(wait_os_condition(request.changed, request.mutex) == OS_THREAD_OK);
    ASSERT(request.result == PROCESS_CONTROL_ACCEPTED);
    ASSERT(unlock_os_mutex(request.mutex) == OS_THREAD_OK);
    ASSERT(join_os_thread(caller, NULL) == OS_THREAD_OK
           && destroy_os_thread(caller) == OS_THREAD_OK);
    ASSERT(destroy_os_condition(request.changed) == OS_THREAD_OK
           && destroy_os_mutex(request.mutex) == OS_THREAD_OK);
    ASSERT(get_process_completion_state(fixture->completion) == PROCESS_FINISHING
           && !read_process_completion(fixture->completion, NULL)
           && process_stop_requested(fixture->target)
           && process_stop_code(fixture->target) == code);
    ASSERT(request_controlled_process_stop(fixture->control, 77) == PROCESS_CONTROL_TERMINAL);
    operation_result_t late_exit = request_program_exit(fixture->target->main_thread, 7);
    ASSERT(!late_exit.is_exception && !fixture->target->explicit_vm_exit
           && process_stop_code(fixture->target) == code);
    return true;
}

typedef struct {
    process_t *target;
    process_completion_t *other;
    bool finished;
} waiting_t;

static void *await_other(void *opaque) {
    waiting_t *waiting = opaque;
    process_outcome_t outcome;
    process_execution_enter(waiting->target);
    waiting->finished =
        wait_for_other_process(waiting->target->main_thread, waiting->other, &outcome);
    process_execution_leave(waiting->target);
    return NULL;
}

/* Both callers race for the same terminal ticket while notification cannot
 * acquire the target model lock. Exactly one code must survive teardown. */
static bool check_racing_requests() {
    fixture_t fixture = {0};
    ASSERT(prepare(&fixture));
    os_mutex_t *mutex = NULL;
    os_condition_t *changed = NULL;
    ASSERT(create_os_mutex(&mutex) == OS_THREAD_OK
           && create_os_condition(&changed) == OS_THREAD_OK);
    request_t requests[2] = {
        {.control = fixture.control, .code = 0, .mutex = mutex, .changed = changed},
        {.control = fixture.control, .code = 42, .mutex = mutex, .changed = changed}};
    os_thread_t *callers[2] = {0};
    process_execution_enter(fixture.target);
    ASSERT(lock_os_mutex(mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; ++i)
        ASSERT(create_os_thread(&callers[i], request_stop, &requests[i], 0) == OS_THREAD_OK);
    while (!requests[0].returned || !requests[1].returned)
        ASSERT(wait_os_condition(changed, mutex) == OS_THREAD_OK);
    ASSERT(unlock_os_mutex(mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; ++i)
        ASSERT(join_os_thread(callers[i], NULL) == OS_THREAD_OK
               && destroy_os_thread(callers[i]) == OS_THREAD_OK);
    ASSERT(destroy_os_condition(changed) == OS_THREAD_OK
           && destroy_os_mutex(mutex) == OS_THREAD_OK);
    size_t winner = requests[0].result == PROCESS_CONTROL_ACCEPTED ? 0 : 1;
    ASSERT(requests[winner].result == PROCESS_CONTROL_ACCEPTED
           && requests[1 - winner].result == PROCESS_CONTROL_TERMINAL
           && process_stop_code(fixture.target) == requests[winner].code
           && !read_process_completion(fixture.completion, NULL));
    process_execution_leave(fixture.target);
    return finish(&fixture,
                  (process_outcome_t){PROCESS_RETURNED, 0},
                  (process_outcome_t){PROCESS_STOPPED, requests[winner].code});
}

static bool check_wait_notification() {
    fixture_t fixture = {0};
    ASSERT(prepare(&fixture));
    process_completion_t *other = create_process_completion();
    ASSERT(other);
    uint64_t ticket = reserve_process_start(other);
    ASSERT(ticket && resolve_process_start(other, ticket, true));
    waiting_t waiting = {.target = fixture.target, .other = other};
    os_thread_t *waiter = NULL;
    ASSERT(create_os_thread(&waiter, await_other, &waiting, 0) == OS_THREAD_OK);
    process_execution_enter(fixture.target);
    while (!fixture.target->stop_waits)
        ASSERT(wait_os_condition(fixture.target->threads_changed, fixture.target->execution_mutex)
               == OS_THREAD_OK);
    ASSERT(accept_under_target_lock(&fixture, 0));
    process_execution_leave(fixture.target);
    ASSERT(join_os_thread(waiter, NULL) == OS_THREAD_OK
           && destroy_os_thread(waiter) == OS_THREAD_OK);
    ASSERT(!waiting.finished && !fixture.target->stop_waits
           && get_process_completion_state(other) == PROCESS_RUNNING);
    ASSERT(finish(&fixture,
                  (process_outcome_t){PROCESS_RETURNED, 0},
                  (process_outcome_t){PROCESS_STOPPED, 0}));
    process_finisher_t finisher = {0};
    ASSERT(claim_process_completion(other, (process_outcome_t){PROCESS_RETURNED, 9}, &finisher)
           && publish_process_completion(&finisher));
    release_process_completion(other);
    return true;
}

static bool check_quarantine_notification() {
    fixture_t fixture = {0};
    ASSERT(prepare(&fixture));
    process_execution_enter(fixture.target);
    fixture.target->active_threads = 1;
    enter_process_foreign_activation(fixture.target);
    ASSERT(accept_under_target_lock(&fixture, 42));
    while (!fixture.target->native_quarantined)
        ASSERT(wait_os_condition(fixture.target->threads_changed, fixture.target->execution_mutex)
               == OS_THREAD_OK);
    ASSERT(retire_process_registration(&fixture.root, 0));
    fixture.initial_retired = true;
    ASSERT(process_registry_host_ready(fixture.registry)
           && !read_process_registry_code(fixture.registry, NULL));
    /* Actual return from the controlled foreign activation permits teardown.
       No host-seal or fictitious completion is claimed by the test. */
    leave_process_foreign_activation(fixture.target);
    fixture.target->active_threads = 0;
    refresh_process_native_quarantine(fixture.target);
    ASSERT(!fixture.target->native_quarantined && !process_registry_host_ready(fixture.registry));
    process_execution_leave(fixture.target);
    return finish(&fixture,
                  (process_outcome_t){PROCESS_RETURNED, 0},
                  (process_outcome_t){PROCESS_STOPPED, 42});
}

bool test_process_control() {
    ASSERT(check_racing_requests() && check_wait_notification() && check_quarantine_notification());
    for (unsigned i = 0; i < 4; ++i) {
        fixture_t fixture = {0};
        ASSERT(prepare(&fixture));
        process_outcome_t expected = {PROCESS_RETURNED, 0};
        if (i == 1) {
            expected = (process_outcome_t){PROCESS_UNCAUGHT_EXCEPTION, 1};
        } else if (i == 2) {
            process_execution_enter(fixture.target);
            operation_result_t exit = request_program_exit(fixture.target->main_thread, 7);
            ASSERT(!exit.is_exception && fixture.target->explicit_vm_exit);
            process_execution_leave(fixture.target);
            expected = (process_outcome_t){PROCESS_EXPLICIT_EXIT, 7};
            ASSERT(request_controlled_process_stop(fixture.control, 0) == PROCESS_CONTROL_TERMINAL);
        } else if (i == 3) {
            /* Preserve the existing synchronous direct host API semantics. */
            ASSERT(request_process_stop(fixture.target, 42)
                   && !request_process_stop(fixture.target, 99));
            expected = (process_outcome_t){PROCESS_STOPPED, 42};
        }
        process_outcome_t fallback = i < 2 ? expected : (process_outcome_t){PROCESS_RETURNED, 0};
        ASSERT(finish(&fixture, fallback, expected));
    }
    return true;
}
