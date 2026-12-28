/** @file host_memory_diagnostics_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Deterministic host diagnostic policy for a physically pending child disposer.
 */
#include "cli/launcher.h"
#include "lib/memory/allocate.h"
#include "lib/process/exit_flush.h"
#include "lib/process/process_registry.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static os_mutex_t *mutex;
static os_condition_t *changed;
static os_thread_t *lanes[2];
static unsigned count;
static bool disposing, release_disposer;

static uint64_t clock_value(void) {
    return 10000;
}

static os_thread_status_t launch(os_thread_function_t run, void *argument) {
    assert(count < sizeof(lanes) / sizeof(*lanes));
    return create_os_thread(&lanes[count++], run, argument, 0);
}

static exit_flush_result_t run_receiver(void *data, const exit_flush_gate_t *gate) {
    assert(data && admit_exit_flush_io(gate));
    return EXIT_FLUSH_OK;
}

static void dispose_receiver(void *data) {
    assert(lock_os_mutex(mutex) == OS_THREAD_OK);
    disposing = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    while (!release_disposer)
        assert(wait_os_condition(changed, mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(mutex) == OS_THREAD_OK);
    FREE(data);
}

static void detached_report(void) {
    size_t baseline = get_allocated_memory_size();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    process_registration_t *child = CALLOC(sizeof(*child));
    assert(registry && reserve_process_registration(&initial, child)
           && commit_process_registration(child));
    assert(create_os_mutex(&mutex) == OS_THREAD_OK
           && create_os_condition(&changed) == OS_THREAD_OK);
    exit_flush_platform_t platform = {clock_value, launch};
    exit_flush_t *flush = arm_exit_flush(&platform);
    assert(flush);
    exit_flush_receiver_t receivers[2] = {{run_receiver, dispose_receiver, ALLOC(17)}};
    assert(dispatch_exit_flush(flush, clock_value(), receivers) == 1);
    exit_flush_result_t results[2];
    wait_exit_flush(flush, results);
    assert(results[0] == EXIT_FLUSH_OK && results[1] == EXIT_FLUSH_ABSENT);
    assert(lock_os_mutex(mutex) == OS_THREAD_OK);
    while (!disposing)
        assert(wait_os_condition(changed, mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(mutex) == OS_THREAD_OK);
    /* Actual successful I/O has published, but the native receiver is held.
       The parent returns normally and the owning registry carries the child's fact. */
    bool detached = release_exit_flush(flush);
    assert(detached);
    assert(retire_owned_process_registration(child, 7, detached)
           && retire_process_registration(&initial, 0));
    assert(finish_process_registry_host(registry) == 0);
    go_exit_diagnostics_t diagnostics = {.detached_cleanup =
                                             process_registry_has_detached_cleanup(registry)};
    assert(diagnostics.detached_cleanup && !diagnostics.explicit_exit);
    destroy_process_registry(registry);
    assert(get_allocated_memory_size() > baseline);
    go_report_exit_memory(&diagnostics);

    assert(lock_os_mutex(mutex) == OS_THREAD_OK);
    release_disposer = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(mutex) == OS_THREAD_OK);
    for (unsigned i = 0; i < count; ++i)
        assert(join_os_thread(lanes[i], NULL) == OS_THREAD_OK
               && destroy_os_thread(lanes[i]) == OS_THREAD_OK);
    assert(destroy_os_condition(changed) == OS_THREAD_OK
           && destroy_os_mutex(mutex) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == baseline);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "detached")) {
        detached_report();
    } else {
        assert(!strcmp(argv[1], "ordinary") || !strcmp(argv[1], "explicit"));
        size_t baseline = get_allocated_memory_size();
        void *allocation = ALLOC(17);
        go_exit_diagnostics_t diagnostics = {.explicit_exit = !strcmp(argv[1], "explicit")};
        go_report_exit_memory(&diagnostics);
        FREE(allocation);
        assert(get_allocated_memory_size() == baseline);
    }
    return 0;
}
