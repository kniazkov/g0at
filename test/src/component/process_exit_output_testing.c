/** @file process_exit_output_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Local VM exit through real native receivers and controlled deadlines.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/process/process_channel.h"
#include "lib/process/process_registry.h"
#include "model/builtin_function.h"
#include "model/context.h"
#include "model/file_stream.h"
#include "model/module_files.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    uintptr_t ends[2];
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned flushed, closed, disposed;
    bool blocked;
    atomic_bool confirmed;
    int status;
    char byte;
} output_t;

typedef struct {
    process_t *vm;
    module_file_t *entry;
    process_completion_t *completion;
    os_thread_t *runner;
    module_compilation_t *code;
    output_t *must_confirm[2];
    builtin_function_object_t storage;
    builtin_function_object_t mark_storage;
    object_static_string_t key;
    object_static_string_t mark_key;
    builtin_function_object_t park_storage, ready_storage, late_storage;
    object_static_string_t park_key, ready_key, late_key;
    process_registration_t *registration;
    int result;
} run_t;

static atomic_uint_fast64_t tick;
static os_thread_t *lanes[4];
static unsigned lane_count;
static bool reject_launch;
static atomic_uint marked;
static os_mutex_t *park_mutex;
static os_condition_t *park_condition;
static bool parked, park_released;

static uint64_t now(void) {
    return atomic_load(&tick);
}

static os_thread_status_t launch(os_thread_function_t fn, void *arg) {
    if (reject_launch)
        return OS_THREAD_ERROR;
    assert(lane_count < 4);
    return create_os_thread(&lanes[lane_count++], fn, arg, 0);
}

static void join_lanes(void) {
    for (unsigned i = 0; i < lane_count; ++i) {
        assert(join_os_thread(lanes[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(lanes[i]) == OS_THREAD_OK);
    }
    lane_count = 0;
}

static void wait_for_call(output_t *output) {
    lock_os_mutex(output->mutex);
    while (!output->flushed)
        assert(wait_os_condition(output->changed, output->mutex) == OS_THREAD_OK);
    unlock_os_mutex(output->mutex);
}

static void unblock(output_t *output) {
    lock_os_mutex(output->mutex);
    output->blocked = false;
    broadcast_os_condition(output->changed);
    unlock_os_mutex(output->mutex);
}

static int flush_output(void *data) {
    output_t *output = data;
    lock_os_mutex(output->mutex);
    ++output->flushed;
    broadcast_os_condition(output->changed);
    while (output->blocked)
        assert(wait_os_condition(output->changed, output->mutex) == OS_THREAD_OK);
    output->status =
        write_process_channel(output->ends[0], &output->byte, 1, child_deadline_after(10000));
    atomic_store(&output->confirmed, output->status == CHANNEL_OK);
    unlock_os_mutex(output->mutex);
    return output->status;
}

static int close_output(void *data) {
    output_t *output = data;
    ++output->closed;
    close_process_channel(output->ends[0]);
    return 0;
}

static void dispose_output(void *data) {
    ++((output_t *)data)->disposed;
}

static resource_control_t *create_output(output_t *sink, char byte, bool blocked) {
    *sink = (output_t){.byte = byte, .blocked = blocked};
    atomic_init(&sink->confirmed, false);
    assert(create_os_mutex(&sink->mutex) == OS_THREAD_OK);
    assert(create_os_condition(&sink->changed) == OS_THREAD_OK);
    assert(create_process_channel(sink->ends));
    resource_control_t *owner = create_resource_control(sink, close_output, dispose_output);
    assert(owner);
    return owner;
}

static void observe_output(output_t *output, char expected) {
    char value = 0;
    assert(read_process_channel(output->ends[1], &value, 1, child_deadline_after(10000))
           == CHANNEL_OK);
    assert(value == expected);
}

static void verify_cleanup(output_t *sink, unsigned count) {
    assert(sink->flushed == count && sink->closed == 1 && sink->disposed == 1);
    if (sink->ends[1])
        close_process_channel(sink->ends[1]);
    assert(destroy_os_condition(sink->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(sink->mutex) == OS_THREAD_OK);
}

static operation_result_t local_exit(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 1);
    int64_t code = get_object_integer_value(args[0]).value;
    assert(code >= 0 && code < 256);
    commit_native_vm_exit(thread->process, (uint8_t)code);
    return operation_success(get_null_object());
}

static operation_result_t mark(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 0);
    atomic_fetch_add(&marked, 1);
    return operation_success(get_null_object());
}

// A reported backend failure arriving after acceptance cannot replace its code.
static operation_result_t late_failure(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 1);
    operation_result_t accepted =
        request_program_exit(thread, get_object_integer_value(args[0]).value);
    assert(!accepted.is_exception);
    thread->native_status = 1;
    thread->process->native_failed = true;
    return accepted;
}

// Controlled foreign activation: use the same ownership and GC wait protocol
// as an uncheckpointed adapter, without an arbitrary sleep or native busy loop.
static operation_result_t park(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 0);
    process_t *process = thread->process;
    gc_participant_t *token = gc_call_wait_begin(thread);
    enter_process_foreign_activation(process);
    size_t depth = process_execution_suspend(process);
    lock_os_mutex(park_mutex);
    parked = true;
    broadcast_os_condition(park_condition);
    while (!park_released)
        assert(wait_os_condition(park_condition, park_mutex) == OS_THREAD_OK);
    unlock_os_mutex(park_mutex);
    process_execution_resume(process, depth);
    leave_process_foreign_activation(process);
    gc_call_wait_end(token);
    return operation_success(get_null_object());
}

static operation_result_t park_ready(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 0);
    lock_os_mutex(park_mutex);
    bool ready = parked;
    unlock_os_mutex(park_mutex);
    return operation_success(get_boolean_object(ready));
}

static void
prepare_run(run_t *run, const char *source, resource_control_t *output, resource_control_t *error) {
    static const builtin_function_t builtin = {.name = U"localExit", .execute = local_exit};
    static const builtin_function_t marker = {.name = U"mark", .execute = mark};
    static const builtin_function_t parker = {.name = U"park",
                                              .execute = park,
                                              .reviewed_wait = true};
    static const builtin_function_t ready = {.name = U"parkReady", .execute = park_ready};
    static const builtin_function_t late = {.name = U"lateFailure", .execute = late_failure};
    static const byte_stream_backend_t bytes = {.flush = flush_output};
    module_source_t input = {.path = "main.goat",
                             .name = "main.goat",
                             .source = (char *)source,
                             .length = strlen(source)};
    module_sources_t sources = {.files = &input, .count = 1};
    *run = (run_t){0};
    module_compilation_error_t compile_error = {0};
    assert(compile_module_sources(&sources, &run->code, &compile_error));
    process_t *vm = run->vm = create_process();
    assert(vm);
    process_execution_enter(vm);
    assert(configure_resource_cleanup(vm, true, true));
    if (output)
        vm->standard_streams[STANDARD_OUTPUT] =
            create_native_byte_stream(vm, output, &bytes, STREAM_WRITABLE, NULL);
    if (error) {
        if (error == output)
            retain_resource_control(error);
        vm->standard_streams[STANDARD_ERROR] =
            create_native_byte_stream(vm, error, &bytes, STREAM_WRITABLE, NULL);
    }
    exit_flush_platform_t platform = {.now = now, .launch = launch};
    assert(configure_native_vm_exit_platform(vm, &platform));
    process_execution_leave(vm);
    module_files_t *files;
    assert(create_module_files_from_snapshot(vm, run->code->metadata, run->code->code, &files));
    run->entry = module_files_main(files);
    assert(prepare_process_launch(vm,
                                  module_files_identity(files),
                                  module_file_id(run->entry),
                                  "/exit/output/main.goat"));
    object_t *scope = module_file_scope(run->entry);
    assert(create_object_property(scope,
                                  get_static_string_object(&run->key, builtin.name),
                                  get_builtin_function_object(&run->storage, &builtin),
                                  true)
           == MSTAT_OK);
    assert(create_object_property(scope,
                                  get_static_string_object(&run->mark_key, marker.name),
                                  get_builtin_function_object(&run->mark_storage, &marker),
                                  true)
           == MSTAT_OK);
    assert(create_object_property(scope,
                                  get_static_string_object(&run->park_key, parker.name),
                                  get_builtin_function_object(&run->park_storage, &parker),
                                  true)
           == MSTAT_OK);
    assert(create_object_property(scope,
                                  get_static_string_object(&run->ready_key, ready.name),
                                  get_builtin_function_object(&run->ready_storage, &ready),
                                  true)
           == MSTAT_OK);
    assert(create_object_property(scope,
                                  get_static_string_object(&run->late_key, late.name),
                                  get_builtin_function_object(&run->late_storage, &late),
                                  true)
           == MSTAT_OK);
    run->completion = create_process_completion();
    uint64_t generation = reserve_process_start(run->completion);
    assert(generation && resolve_process_start(run->completion, generation, true));
}

static void *run_vm(void *argument) {
    run_t *run = argument;
    run->result = run_module_file(run->vm, run->entry);
    // Observe successful native writes before the public completion boundary.
    for (unsigned i = 0; i < 2; ++i)
        if (run->must_confirm[i])
            assert(atomic_load(&run->must_confirm[i]->confirmed));
    process_finisher_t finish = {0};
    process_outcome_kind_t kind = run->vm->explicit_vm_exit         ? PROCESS_EXPLICIT_EXIT
                                  : process_stop_requested(run->vm) ? PROCESS_STOPPED
                                  : run->result                     ? PROCESS_UNCAUGHT_EXCEPTION
                                                                    : PROCESS_RETURNED;
    process_outcome_t result = {kind, (uint8_t)run->result};
    assert(claim_process_completion(run->completion, result, &finish));
    assert(publish_process_completion(&finish));
    return NULL;
}

static void attach_run(run_t *run, process_registration_t *registration) {
    process_execution_enter(run->vm);
    assert(configure_process_host_registration(run->vm, registration));
    process_execution_leave(run->vm);
    run->registration = registration;
}

static void start_run(run_t *run) {
    assert(create_os_thread(&run->runner, run_vm, run, 0) == OS_THREAD_OK);
}

static void expect_run(run_t *run, int code, process_outcome_kind_t kind) {
    assert(join_os_thread(run->runner, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(run->runner) == OS_THREAD_OK);
    process_outcome_t visible;
    assert(read_process_completion(run->completion, &visible));
    assert(visible.kind == kind && visible.code == code && run->result == code);
    destroy_process(run->vm);
    if (run->registration)
        assert(retire_process_registration(run->registration, (uint8_t)code));
    release_process_completion(run->completion);
    free_module_compilation(run->code);
}

static void advance(run_t *run, uint64_t time) {
    process_execution_enter(run->vm);
    assert(time >= now() && run->vm->exit_flush_dispatched);
    atomic_store(&tick, time);
    notify_exit_flush_clock_changed(run->vm->exit_flush);
    process_execution_leave(run->vm);
}

static void default_outputs(void) {
    run_t run;
    prepare_run(&run, "stdout.writeByte(65); stderr.writeByte(66); localExit(7);", NULL, NULL);
    assert(run.vm->standard_streams[STANDARD_OUTPUT] && run.vm->standard_streams[STANDARD_ERROR]);
    start_run(&run);
    expect_run(&run, 7, PROCESS_EXPLICIT_EXIT);
    join_lanes();
}

static void fast_outputs(bool alias) {
    output_t a, b;
    resource_control_t *output_control = create_output(&a, 'A', false);
    resource_control_t *error_control = alias ? output_control : create_output(&b, 'B', false);
    run_t run;
    prepare_run(&run, "localExit(7);", output_control, error_control);
    run.must_confirm[0] = &a;
    run.must_confirm[1] = alias ? &a : &b;
    start_run(&run);
    expect_run(&run, 7, PROCESS_EXPLICIT_EXIT);
    join_lanes();
    observe_output(&a, 'A');
    verify_cleanup(&a, 1);
    if (!alias) {
        observe_output(&b, 'B');
        verify_cleanup(&b, 1);
    }
}

static void unavailable_and_error(bool unavailable) {
    output_t a, b;
    resource_control_t *output_control = create_output(&a, 'A', false);
    resource_control_t *error_control = create_output(&b, 'B', false);
    resource_cleanup_batch_t cleanup = {0};
    assert(request_resource_close(error_control, &cleanup));
    drain_resource_cleanup_batch(&cleanup);
    close_process_channel(a.ends[1]);
    a.ends[1] = 0;
    reject_launch = unavailable;
    run_t run;
    prepare_run(&run, "localExit(0);", output_control, error_control);
    start_run(&run);
    expect_run(&run, 0, PROCESS_EXPLICIT_EXIT);
    join_lanes();
    reject_launch = false;
    if (!unavailable)
        assert(a.status != CHANNEL_OK);
    verify_cleanup(&a, unavailable ? 0 : 1);
    verify_cleanup(&b, 0);
}

static void bounded_outputs(bool held_lease) {
    output_t a, b, peer;
    resource_control_t *out = create_output(&a, 'A', true);
    resource_control_t *err = create_output(&b, 'B', !held_lease);
    resource_operation_t held = {0};
    if (held_lease)
        assert(begin_resource_operation(err, &held));
    run_t first, second;
    prepare_run(&first, "localExit(7);", out, err);
    uint64_t selected = now();
    start_run(&first);
    wait_for_call(&a);
    if (!held_lease)
        wait_for_call(&b);
    assert(!read_process_completion(first.completion, NULL));
    assert(run_module_file(first.vm, first.entry) == 1); // Active VM, not the selected 7.
    advance(&first, selected + 600);
    resource_control_t *other = create_output(&peer, 'P', false);
    prepare_run(&second, "localExit(0);", other, other);
    start_run(&second);
    expect_run(&second, 0, PROCESS_EXPLICIT_EXIT);
    observe_output(&peer, 'P');
    assert(!read_process_completion(first.completion, NULL));
    assert(!request_process_stop(first.vm, 99));
    advance(&first, selected + 1000);
    expect_run(&first, 7, PROCESS_EXPLICIT_EXIT);
    if (held_lease) {
        resource_cleanup_batch_t cleanup = {0};
        end_resource_operation(&held, &cleanup);
        drain_resource_cleanup_batch(&cleanup);
    } else
        unblock(&b);
    unblock(&a);
    join_lanes();
    observe_output(&a, 'A');
    if (!held_lease)
        observe_output(&b, 'B');
    verify_cleanup(&a, 1);
    verify_cleanup(&b, held_lease ? 0 : 1);
    verify_cleanup(&peer, 1);
}

static void interleaved_deadlines(void) {
    output_t a, b;
    resource_control_t *first_output = create_output(&a, 'A', true);
    resource_control_t *second_output = create_output(&b, 'B', true);
    run_t first, second;
    prepare_run(&first, "localExit(7);", first_output, first_output);
    prepare_run(&second, "localExit(0);", second_output, second_output);
    uint64_t start = now();
    start_run(&first);
    wait_for_call(&a);
    advance(&first, start + 600);
    second.must_confirm[0] = &b;
    start_run(&second);
    wait_for_call(&b);
    advance(&first, start + 1000);
    expect_run(&first, 7, PROCESS_EXPLICIT_EXIT);
    advance(&second, start + 1000);
    assert(!read_process_completion(second.completion, NULL));
    unblock(&b);
    expect_run(&second, 0, PROCESS_EXPLICIT_EXIT);
    unblock(&a);
    join_lanes();
    observe_output(&a, 'A');
    observe_output(&b, 'B');
    verify_cleanup(&a, 1);
    verify_cleanup(&b, 1);
}

static void ordinary_completion(bool stopped) {
    output_t a;
    resource_control_t *owner = create_output(&a, 'A', false);
    run_t run;
    prepare_run(&run, stopped ? "localExit(7);" : "1 + 2;", owner, owner);
    if (stopped)
        assert(request_process_stop(run.vm, 0));
    start_run(&run);
    expect_run(&run, 0, stopped ? PROCESS_STOPPED : PROCESS_RETURNED);
    join_lanes();
    verify_cleanup(&a, 0);
}

static void public_exit_winners(void) {
    output_t a, b;
    run_t parent, child;
    atomic_store(&marked, 0);
    // The worker first reaches the loop; the main thread wins with zero.
    // Neither its finally nor the other worker's pending code may run.
    prepare_run(&parent,
                "var ready=false; spawn(func(){ ready=true; while(true){} exit(7); });"
                "while(!ready){} try { exit(0); } catch(e) { mark(); } finally { mark(); }",
                create_output(&a, '0', false),
                NULL);
    // Joining a worker until it exits selects 7 first. The catch/finally
    // around the interrupted join and the second exit are not executed.
    prepare_run(&child,
                "const worker=spawn(func(){ try { exit(7); } finally { mark(); } });"
                "try { join(worker); exit(0); } catch(e) { mark(); } finally { mark(); }",
                create_output(&b, '7', false),
                NULL);
    start_run(&parent);
    start_run(&child);
    expect_run(&parent, 0, PROCESS_EXPLICIT_EXIT);
    expect_run(&child, 7, PROCESS_EXPLICIT_EXIT);
    join_lanes();
    observe_output(&a, '0');
    observe_output(&b, '7');
    verify_cleanup(&a, 1);
    verify_cleanup(&b, 1);
    assert(!atomic_load(&marked));
}

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned waiting;
    unsigned next;
} exit_race_t;

typedef struct {
    exit_race_t *race;
    thread_t *thread;
    unsigned order;
    uint8_t code;
} exit_contender_t;

static void *contend_exit(void *data) {
    exit_contender_t *contender = data;
    exit_race_t *race = contender->race;
    lock_os_mutex(race->mutex);
    ++race->waiting;
    broadcast_os_condition(race->changed);
    while (race->next != contender->order)
        assert(wait_os_condition(race->changed, race->mutex) == OS_THREAD_OK);
    unlock_os_mutex(race->mutex);
    process_execution_enter(contender->thread->process);
    operation_result_t result = request_program_exit(contender->thread, contender->code);
    assert(!result.is_exception && result.value == get_null_object());
    DECREF(result.value);
    process_execution_leave(contender->thread->process);
    lock_os_mutex(race->mutex);
    ++race->next;
    broadcast_os_condition(race->changed);
    unlock_os_mutex(race->mutex);
    return NULL;
}

static void public_exit_arbiter(uint8_t winner) {
    output_t output;
    run_t run;
    prepare_run(&run, "mark();", create_output(&output, 'W', false), NULL);
    exit_race_t race = {0};
    assert(create_os_mutex(&race.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&race.changed) == OS_THREAD_OK);
    process_execution_enter(run.vm);
    thread_t *second = create_thread(run.vm, create_context(run.vm, get_root_context(), NULL));
    process_execution_leave(run.vm);
    exit_contender_t contenders[2] = {
        {&race, run.vm->main_thread, 1, winner},
        {&race, second, 2, winner ? 0 : 7},
    };
    os_thread_t *workers[2] = {0};
    for (unsigned i = 0; i < 2; ++i)
        assert(create_os_thread(&workers[i], contend_exit, &contenders[i], 0) == OS_THREAD_OK);
    // Both calls have arrived before either is allowed to claim the exit.
    lock_os_mutex(race.mutex);
    while (race.waiting != 2)
        assert(wait_os_condition(race.changed, race.mutex) == OS_THREAD_OK);
    race.next = 1;
    broadcast_os_condition(race.changed);
    unlock_os_mutex(race.mutex);
    for (unsigned i = 0; i < 2; ++i) {
        assert(join_os_thread(workers[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(workers[i]) == OS_THREAD_OK);
    }
    assert(process_stop_requested(run.vm) && process_stop_code(run.vm) == winner);
    process_execution_enter(run.vm);
    settle_process_exit_output(run.vm);
    process_execution_leave(run.vm);
    start_run(&run);
    expect_run(&run, winner, PROCESS_EXPLICIT_EXIT);
    join_lanes();
    observe_output(&output, 'W');
    verify_cleanup(&output, 1);
    assert(destroy_os_condition(race.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(race.mutex) == OS_THREAD_OK);
}

static void public_registered_order(bool parent_first) {
    process_registration_t initial = {0}, descendant = {0};
    process_registry_t *registry = create_process_registry(&initial);
    assert(registry && reserve_process_registration(&initial, &descendant));
    assert(commit_process_registration(&descendant));
    run_t parent, child;
    output_t output;
    // The later child has a real native output flush held by the harness.
    // It cannot publish completion or retire while the parent is gone.
    prepare_run(&parent, "exit(3);", NULL, NULL);
    prepare_run(&child, "exit(7);", create_output(&output, 'C', true), NULL);
    attach_run(&parent, &initial);
    attach_run(&child, &descendant);
    start_run(&child);
    wait_for_call(&output);
    if (parent_first) {
        start_run(&parent);
        expect_run(&parent, 3, PROCESS_EXPLICIT_EXIT);
        assert(!process_registry_host_ready(registry));
        unblock(&output);
        expect_run(&child, 7, PROCESS_EXPLICIT_EXIT);
    } else {
        unblock(&output);
        expect_run(&child, 7, PROCESS_EXPLICIT_EXIT);
        assert(!process_registry_host_ready(registry));
        start_run(&parent);
        expect_run(&parent, 3, PROCESS_EXPLICIT_EXIT);
    }
    assert(finish_process_registry_host(registry) == 3);
    destroy_process_registry(registry);
    join_lanes();
    observe_output(&output, 'C');
    verify_cleanup(&output, 1);
}

static void release_park(void) {
    lock_os_mutex(park_mutex);
    park_released = true;
    broadcast_os_condition(park_condition);
    unlock_os_mutex(park_mutex);
}

static void public_quarantine_flush(bool return_early) {
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    assert(registry);
    assert(create_os_mutex(&park_mutex) == OS_THREAD_OK);
    assert(create_os_condition(&park_condition) == OS_THREAD_OK);
    parked = park_released = false;
    atomic_store(&marked, 0);
    run_t run;
    output_t output;
    prepare_run(&run,
                "spawn(func(){ park(); mark(); }); while(!parkReady()){} exit(7);",
                create_output(&output, 'Q', true),
                NULL);
    attach_run(&run, &initial);
    start_run(&run);
    wait_for_call(&output);
    // The sole runnable thread is waiting for the actual output stage.
    process_execution_enter(run.vm);
    while (run.vm->active_threads != run.vm->foreign_activations)
        assert(wait_os_condition(run.vm->threads_changed, run.vm->execution_mutex) == OS_THREAD_OK);
    assert(run.vm->active_threads == 1 && run.vm->exit_flush_dispatched);
    assert(!process_registry_host_ready(registry));
    process_execution_leave(run.vm);
    if (return_early)
        release_park();
    unblock(&output);
    if (!return_early) {
        process_execution_enter(run.vm);
        while (run.vm->exit_flush_dispatched)
            assert(wait_os_condition(run.vm->threads_changed, run.vm->execution_mutex)
                   == OS_THREAD_OK);
        assert(process_registry_host_ready(registry));
        assert(!read_process_completion(run.completion, NULL));
        process_execution_leave(run.vm);
        release_park();
    }
    expect_run(&run, 7, PROCESS_EXPLICIT_EXIT);
    assert(finish_process_registry_host(registry) == 7);
    destroy_process_registry(registry);
    join_lanes();
    observe_output(&output, 'Q');
    verify_cleanup(&output, 1);
    assert(!atomic_load(&marked));
    assert(destroy_os_condition(park_condition) == OS_THREAD_OK);
    assert(destroy_os_mutex(park_mutex) == OS_THREAD_OK);
}

static void public_resource_unwind(void) {
    const char *sources[] = {
        "func(){ const local=stderr.encodedAs(\"utf-8\"); exit(7); }(); mark();",
        "spawn(func(){ const local=stderr.encodedAs(\"utf-8\"); exit(7); mark(); });",
    };
    for (unsigned i = 0; i < 2; ++i) {
        run_t run;
        atomic_store(&marked, 0);
        prepare_run(&run, sources[i], NULL, NULL);
        start_run(&run);
        expect_run(&run, 7, PROCESS_EXPLICIT_EXIT);
        join_lanes();
        assert(!atomic_load(&marked));
    }
}

static void public_backend_precedence(void) {
    for (unsigned code = 0; code <= 7; code += 7) {
        run_t run;
        atomic_store(&marked, 0);
        prepare_run(&run, code ? "lateFailure(7); mark();" : "lateFailure(0); mark();", NULL, NULL);
        start_run(&run);
        expect_run(&run, (int)code, PROCESS_EXPLICIT_EXIT);
        join_lanes();
        assert(!atomic_load(&marked));
    }
}

static void public_ordinary_outcomes(void) {
    run_t run;
    output_t output;
    prepare_run(&run,
                "try { exit(-1); throw 9; } catch(e) { "
                "if(e != Exceptions.INVALID_ARGUMENT) { throw e; } }",
                create_output(&output, 'R', false),
                NULL);
    start_run(&run);
    expect_run(&run, 0, PROCESS_RETURNED);
    join_lanes();
    verify_cleanup(&output, 0);
    prepare_run(&run, "throw 42;", create_output(&output, 'E', false), NULL);
    start_run(&run);
    expect_run(&run, 1, PROCESS_UNCAUGHT_EXCEPTION);
    join_lanes();
    verify_cleanup(&output, 0);
}

int main(void) {
    size_t memory = get_allocated_memory_size();
    atomic_init(&tick, 20000);
    atomic_init(&marked, 0);
    default_outputs();
    fast_outputs(false);
    fast_outputs(true);
    unavailable_and_error(false);
    unavailable_and_error(true);
    bounded_outputs(false);
    bounded_outputs(true);
    interleaved_deadlines();
    ordinary_completion(false);
    ordinary_completion(true);
    public_exit_winners();
    public_exit_arbiter(0);
    public_exit_arbiter(7);
    public_registered_order(true);
    public_registered_order(false);
    public_quarantine_flush(false);
    public_quarantine_flush(true);
    public_resource_unwind();
    public_backend_precedence();
    public_ordinary_outcomes();
    assert(get_allocated_memory_size() == memory);
    return 0;
}
