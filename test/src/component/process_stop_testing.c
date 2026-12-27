/** @file process_stop_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Ordinary cooperative stop at the bytecode and join boundaries.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/process/process_registry.h"
#include "model/builtin_function.h"
#include "model/module_files.h"
#include "model/process_control.h"
#include "model/thread.h"
#include "vm/vm.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static os_mutex_t *gate;
static os_condition_t *ready;
static bool entered, expect_join, reject_spawn;
static object_t *stop_probe;

static operation_result_t checkpoint(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count);
    process_t *vm = thread->process;
    /* For the join case wake only after the real caller has registered its wait. */
    if (expect_join)
        while (vm->main_thread->waiting_for != thread)
            assert(wait_os_condition(vm->threads_changed, vm->execution_mutex) == OS_THREAD_OK);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    entered = true;
    assert(signal_os_condition(ready) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    if (reject_spawn) {
        /* Keep the execution lock. The host must publish acceptance before
           acquiring it; this attempted spawn therefore loses deterministically. */
        while (!process_stop_requested(vm)) {
        }
        operation_result_t refused = spawn_program_thread(thread, stop_probe, NULL, 0);
        assert(refused.is_exception && vm->active_threads == 1);
    }
    return operation_success(get_null_object());
}

static operation_result_t unreachable(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)count;
    (void)thread;
    abort();
}

typedef struct {
    process_t *vm;
    module_file_t *entry;
    int result;
} run_t;

static void *run_vm(void *argument) {
    run_t *run = argument;
    run->result = run_module_file(run->vm, run->entry);
    return NULL;
}

static void check(const char *source,
                  bool joining,
                  bool finish,
                  bool probe_spawn,
                  uint8_t code,
                  bool controlled) {
    expect_join = joining;
    reject_spawn = probe_spawn;
    entered = false;
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&ready) == OS_THREAD_OK);
    module_source_t input = {.path = "main.goat",
                             .name = "main.goat",
                             .source = (char *)source,
                             .length = strlen(source)};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_t *compiled = NULL;
    module_compilation_error_t error = {0};
    assert(compile_module_sources(&sources, &compiled, &error));
    process_t *vm = create_process();
    assert(vm);
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(vm, compiled->metadata, compiled->code, &files));
    module_file_t *entry = module_files_main(files);
    assert(prepare_process_launch(vm,
                                  module_files_identity(files),
                                  module_file_id(entry),
                                  "/stop/main.goat"));
    static const builtin_function_t builtins[] = {{.name = U"checkpoint", .execute = checkpoint},
                                                  {.name = U"unreachable", .execute = unreachable}};
    builtin_function_object_t storage[2] = {0};
    object_static_string_t keys[2] = {0};
    for (unsigned i = 0; i < 2; ++i)
        assert(create_object_property(module_file_scope(entry),
                                      get_static_string_object(&keys[i], builtins[i].name),
                                      get_builtin_function_object(&storage[i], &builtins[i]),
                                      true)
               == MSTAT_OK);
    stop_probe = get_builtin_function_object(&storage[1], &builtins[1]);
    process_registration_t initial = {0}, member = {0};
    process_registry_t *registry = NULL;
    process_completion_t *completion = NULL;
    process_control_t *control = NULL;
    if (controlled) {
        registry = create_process_registry(&initial);
        completion = create_process_completion();
        assert(registry && completion);
        uint64_t ticket = reserve_process_start(completion);
        assert(ticket && reserve_process_registration(&initial, &member));
        control = prepare_process_control(completion, NULL);
        assert(control && commit_process_registration(&member));
        process_execution_enter(vm);
        assert(configure_process_host_registration(vm, &member));
        admit_process_control(control, vm);
        process_execution_leave(vm);
        assert(resolve_process_start(completion, ticket, true));
    }
    run_t run = {vm, entry, -1};
    os_thread_t *host;
    assert(create_os_thread(&host, run_vm, &run, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(ready, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    if (!finish) {
        if (controlled) {
            assert(request_controlled_process_stop(control, code) == PROCESS_CONTROL_ACCEPTED);
            assert(request_controlled_process_stop(control, 99) == PROCESS_CONTROL_TERMINAL);
            assert(get_process_completion_state(completion) == PROCESS_FINISHING
                   && !read_process_completion(completion, NULL));
        } else {
            assert(request_process_stop(vm, code));
            assert(!request_process_stop(vm, 99));
        }
    }
    assert(join_os_thread(host, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(host) == OS_THREAD_OK);
    assert(run.result == code && !vm->active_threads && !vm->finished_workers && !vm->execution);
    assert(!vm->main_thread->waiting_for);
    if (!finish) {
        process_t *sibling = create_process();
        assert(sibling && !process_stop_requested(sibling));
        destroy_process(sibling);
    }
    if (controlled) {
        process_outcome_t expected = {finish ? PROCESS_RETURNED : PROCESS_STOPPED, code};
        process_outcome_t outcome;
        process_finisher_t finisher = {0};
        finish_process_control(control, expected, &outcome, &finisher);
        assert(outcome.kind == expected.kind && outcome.code == expected.code);
        assert(!read_process_completion(completion, NULL));
        destroy_process(vm);
        assert(publish_process_completion(&finisher));
        assert(read_process_completion(completion, &outcome) && outcome.code == code);
        assert(retire_process_registration(&member, code)
               && retire_process_registration(&initial, 0));
        assert(wait_process_registry(registry) == 0);
        destroy_process_registry(registry);
        release_process_control(control);
        release_process_completion(completion);
    } else {
        destroy_process(vm);
    }
    free_module_compilation(compiled);
    assert(destroy_os_condition(ready) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    check("checkpoint(); while(true) {}", false, false, false, 0, false);
    check("checkpoint(); unreachable();", false, false, true, 23, false);
    check("var t = spawn(func(){checkpoint(); while(true) {}});"
          "try { join(t); } catch(e) { unreachable(); } finally { unreachable(); }",
          true,
          false,
          false,
          42,
          false);
    check("spawn(func(){checkpoint();});", false, true, false, 0, false);
    check("checkpoint(); while(true) {}", false, false, false, 0, true);
    check("checkpoint(); unreachable();", false, false, true, 23, true);
    check("var t = spawn(func(){checkpoint(); while(true) {}});"
          "try { join(t); } catch(e) { unreachable(); } finally { unreachable(); }",
          true,
          false,
          false,
          42,
          true);
    check("spawn(func(){checkpoint();});", false, true, false, 0, true);
    assert(get_allocated_memory_size() == before);
}
