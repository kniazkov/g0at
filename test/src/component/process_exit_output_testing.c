/** @file process_exit_output_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Local VM exit through real native receivers and controlled deadlines.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/process/process_channel.h"
#include "model/builtin_function.h"
#include "model/file_stream.h"
#include "model/module_files.h"
#include "model/resource_release.h"
#include "model/thread.h"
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
    object_static_string_t key;
    int result;
} run_t;

static atomic_uint_fast64_t tick;
static os_thread_t *lanes[4];
static unsigned lane_count;
static bool reject_launch;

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

static void
prepare_run(run_t *run, const char *source, resource_control_t *output, resource_control_t *error) {
    static const builtin_function_t builtin = {.name = U"localExit", .execute = local_exit};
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
    process_outcome_kind_t kind = run->vm->native_terminal_stop     ? PROCESS_EXPLICIT_EXIT
                                  : process_stop_requested(run->vm) ? PROCESS_STOPPED
                                                                    : PROCESS_RETURNED;
    process_outcome_t result = {kind, (uint8_t)run->result};
    assert(claim_process_completion(run->completion, result, &finish));
    assert(publish_process_completion(&finish));
    return NULL;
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

int main(void) {
    size_t memory = get_allocated_memory_size();
    atomic_init(&tick, 20000);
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
    assert(get_allocated_memory_size() == memory);
    return 0;
}
