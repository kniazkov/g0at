/** @file process_wait_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stopping a VM cancels its own wait rather than its target.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "model/module_files.h"
#include "model/thread.h"
#include "vm/vm.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    process_t *a;
    process_completion_t *result;
    process_outcome_t outcome;
    bool completed;
} fixture_t;

static void *await_result(void *opaque) {
    fixture_t *f = opaque;
    process_execution_enter(f->a);
    f->completed = wait_for_other_process(f->a->main_thread, f->result, &f->outcome);
    process_execution_leave(f->a);
    return NULL;
}

static void finish_target(process_t *b, process_completion_t *record) {
    char source[] = "external answer=40+2;";
    module_source_t input = {.path = "target.goat",
                             .name = "target.goat",
                             .source = source,
                             .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_error_t error = {0};
    module_compilation_t *compiled = NULL;
    assert(compile_module_sources(&sources, &compiled, &error));
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(b, compiled->metadata, compiled->code, &files));
    module_file_t *entry = module_files_main(files);
    assert(prepare_process_launch(b,
                                  module_files_identity(files),
                                  module_file_id(entry),
                                  "/wait/target.goat"));
    int code = run_module_file(b, entry);
    assert(code == 0);
    object_static_string_t key = {0};
    object_t *answer =
        get_object_property(module_file_scope(entry), get_static_string_object(&key, U"answer"));
    assert(answer && get_object_integer_value(answer).value == 42);
    process_finisher_t finisher = {0};
    assert(
        claim_process_completion(record, (process_outcome_t){PROCESS_RETURNED, code}, &finisher));
    destroy_process(b);
    free_module_compilation(compiled);
    clear_module_compilation_error(&error);
    assert(publish_process_completion(&finisher));
}

static void check(bool cancel_first) {
    process_t *a = create_process(), *b = create_process();
    assert(a && b);
    process_completion_t *record = create_process_completion();
    assert(record);
    uint64_t launch = reserve_process_start(record);
    assert(resolve_process_start(record, launch, true));
    fixture_t f = {.a = a, .result = record, .outcome = {PROCESS_STOPPED, 91}};
    os_thread_t *waiter;
    assert(create_os_thread(&waiter, await_result, &f, 0) == OS_THREAD_OK);
    process_execution_enter(a);
    while (!a->stop_waits)
        assert(wait_os_condition(a->threads_changed, a->execution_mutex) == OS_THREAD_OK);
    /* Holding A's lock keeps the hook registered while both operations are ordered. */
    if (cancel_first) {
        assert(request_process_stop(a, 42));
        assert(!read_process_completion(record, NULL));
    }
    assert(!process_stop_requested(b));
    finish_target(b, record);
    if (!cancel_first)
        assert(request_process_stop(a, 42));
    process_execution_leave(a);
    assert(join_os_thread(waiter, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(waiter) == OS_THREAD_OK);
    assert(f.completed == !cancel_first);
    assert(f.outcome.code == (cancel_first ? 91 : 0));
    assert(!a->stop_waits && process_stop_code(a) == 42);
    process_waiter_t late = register_process_waiter(record);
    release_process_completion(record);
    process_outcome_t observed = wait_process_completion(&late);
    assert(observed.kind == PROCESS_RETURNED && observed.code == 0);
    destroy_process(a);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    check(true);
    check(false);
    assert(get_allocated_memory_size() == before);
}
