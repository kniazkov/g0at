/** @file resource_native_failure_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Resource cleanup across terminal VM callback failures and cancellation.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/memory/allocate.h"
#include "model/array.h"
#include "model/array_internal.h"
#include "model/builtin_function.h"
#include "model/context.h"
#include "model/native_library.h"
#include "model/resource_release.h"
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static process_t *process;
static os_mutex_t *gate;
static os_condition_t *changed;
static bool entered, permitted, cancel_mode, backend_mode, exception_mode;
static bool keep_owner, keep_operation;
static bool pending_mode;
static unsigned pending_closes, pending_disposals, released_arguments;
static object_vtbl_t argument_vtbl;
static void (*release_argument)(object_t *);

static void finalize_argument(object_t *argument) {
    assert(!released_arguments++ && !pending_closes);
    release_argument(argument);
}

static int close_pending(void *payload) {
    (void)payload;
    assert(!os_mutex_depth(process->execution_mutex));
    assert(exception_mode || process->native_failed || process->exit_requested);
    assert(!pending_closes++);
    return -23;
}

static void dispose_pending(void *payload) {
    (void)payload;
    assert(pending_closes == 1 && !pending_disposals++);
}

static unsigned effects;
static atomic_uint closes, disposals;
static object_t *owner, *saved;
static gc_root_handle_t saved_root;
static resource_control_t *control;
static resource_operation_t operation;
static object_vtbl_t original, instrumented;

static int close_native(void *data) {
    (void)data;
    assert(!os_mutex_depth(process->execution_mutex));
    assert(atomic_fetch_add(&closes, 1) == 0);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    entered = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    while (!permitted)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return -17; /* Cleanup failure must not overwrite cancellation/backend/exception. */
}

static void dispose_native(void *data) {
    (void)data;
    assert(atomic_fetch_add(&disposals, 1) == 0);
}

static void *peer(void *unused) {
    (void)unused;
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    /* No model references belong to this external observer. Obtaining the model
       lock proves native close released it, including process-wide stop paths. */
    process_execution_enter(process);
    assert(exception_mode || process->native_failed || process->exit_requested);
    if (!keep_owner && !keep_operation) {
        gc_session_t *session = process->gc_session;
        assert(session && session->participants);
        for (gc_participant_t *p = session->participants; p; p = p->next)
            assert(p->published && !p->blocked);
        assert(gc_session_request(session));
        /* Stop still refuses GC; do not make teardown depend on collecting or
           on running another Goat instruction after a terminal native error. */
        assert(gc_session_poll(session) == (exception_mode ? GC_COLLECTED : GC_DEFERRED));
    } else {
        assert(!process->gc_session && !process->execution);
    }
    process_execution_leave(process);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    permitted = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return NULL;
}

static void finalize(object_t *object) {
    assert(object == owner && control && process->draining_releases);
    assert(!process->gc_collecting && !process->destroying);
    assert(os_mutex_depth(process->execution_mutex));
    assert(!atomic_load(&closes));
    release_model_resource(process, &control);
    owner = NULL;
    original.finalize_last_ref(object);
}

static bool sweep(object_t *object) {
    assert(((array_object_t *)object)->state != UNMARKED);
    return original.sweep(object);
}

static void release(object_t *object) {
    (void)object;
    assert(!"resource reached unsupported process teardown");
}

static operation_result_t resource(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && !owner && model_resource_cleanup_batch(process));
    control = create_resource_control(NULL, close_native, dispose_native);
    assert(control);
    owner = create_array_object(process, (object_array_t){0});
    original = *owner->vtbl;
    instrumented = original;
    instrumented.finalize_last_ref = finalize;
    instrumented.sweep = sweep;
    instrumented.release = release;
    owner->vtbl = &instrumented;
    if (keep_owner) {
        saved = owner;
        INCREF(saved);
        saved_root = register_gc_root(process, saved);
        assert(saved_root.serial);
    }
    if (keep_operation) {
        size_t depth = process_execution_suspend(process);
        assert(begin_resource_operation(control, &operation));
        process_execution_resume(process, depth);
    }
    return operation_success(owner);
}

static operation_result_t arm(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && owner && !effects);
    ++effects;
    if (cancel_mode) {
        process->exit_requested = true;
        process->exit_code = 7;
    }
    if (backend_mode)
        thread->native_status = GOAT_NATIVE_BAD_REQUEST;
    return operation_success(get_null_object());
}

/* Keep a pending cleanup in the outer CALL while the VM unwinds both inner frames. */
static operation_result_t invoke(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == (pending_mode ? 2 : 1));
    if (pending_mode) {
        argument_vtbl = *args[1]->vtbl;
        release_argument = argument_vtbl.finalize_last_ref;
        argument_vtbl.finalize_last_ref = finalize_argument;
        args[1]->vtbl = &argument_vtbl;
        resource_cleanup_task_t *task =
            create_resource_cleanup_task(NULL, close_pending, dispose_pending);
        assert(enqueue_resource_cleanup(model_resource_cleanup_batch(process), &task));
    }
    exception_t failure = {0};
    object_t *result =
        vm_call_callback(thread, args[0], NULL, args + 1, count - 1, NULL, 0, &failure);
    assert(!result && failure.value && !pending_closes && !released_arguments);
    if (exception_mode) {
        thread->exception = failure;
        INCREF(failure.value);
        return (operation_result_t){failure.value, true, failure.trace};
    }
    clear_exception(&failure);
    return operation_success(get_null_object());
}

static void deferred(node_t *node, code_builder_t *builder, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, builder, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        deferred(get_node_child(node, i), builder, data);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *selection = argv[1];
    pending_mode = !strncmp(selection, "pending-", 8);
    if (pending_mode)
        selection += 8;
    const char *scenario = strchr(selection, '-');
    assert(scenario);
    ++scenario;
    keep_owner = !strncmp(selection, "owner-", 6);
    keep_operation = !strncmp(selection, "operation-", 10);
    cancel_mode = !strcmp(scenario, "cancel") || !strcmp(scenario, "cancel-backend");
    backend_mode = !strcmp(scenario, "failed") || !strcmp(scenario, "cancel-backend");
    exception_mode = !strcmp(scenario, "exception");
    assert(cancel_mode || backend_mode || exception_mode);
    size_t baseline = get_allocated_memory_size();
    process = create_process();
    assert(process);
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&changed) == OS_THREAD_OK);
    process_execution_enter(process);
    assert(configure_resource_cleanup(process, true, true));
    assert(configure_gc_boundaries(process, true, true));
    process_execution_leave(process);
    static const builtin_function_t functions[] = {
        {.name = U"resource", .execute = resource},
        {.name = U"arm", .execute = arm},
        {.name = U"invoke", .execute = invoke, .reviewed_callback = true}};
    builtin_function_object_t storage[3] = {0};
    object_static_string_t keys[3] = {0};
    for (size_t i = 0; i < 3; ++i)
        assert(create_object_property(process->main_thread->context->data,
                                      get_static_string_object(&keys[i], functions[i].name),
                                      get_builtin_function_object(&storage[i], &functions[i]),
                                      true)
               == MSTAT_OK);
    string_value_t source =
        pending_mode ? STATIC_STRING(U"var g=func(){var r=resource();arm();throw [42];};"
                                     U"var f=func(arg){if(arg[0]!=73)throw 98;g();throw "
                                     U"99;};invoke(f,[73]);throw 100;")
                     : STATIC_STRING(U"var g=func(){var r=resource();arm();throw [42];};"
                                     U"var f=func(){g();throw 99;};invoke(f);throw 100;");
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *node = parse_analysis_test_program(&memory, source);
    assert(node);
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    generate_bytecode_from_node(node, builder, data);
    deferred(node, builder, data);
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    destroy_arena(arena);
    os_thread_t *observer;
    assert(create_os_thread(&observer, peer, NULL, 0) == OS_THREAD_OK);
    context_t *entry_context = process->main_thread->context;
    assert(run(process, code) == (cancel_mode && !backend_mode ? 7 : 1));
    assert(effects == 1);
    assert(pending_closes == (unsigned)pending_mode && pending_disposals == pending_closes);
    assert(!process->main_thread->native_attempts && !process->main_thread->native_successes
           && !process->main_thread->native_retries);
    assert(!process->gc_session && !process->execution);
    assert(process->main_thread->context == (exception_mode ? get_root_context() : entry_context));
    assert(released_arguments == (unsigned)pending_mode);
    assert(!process->main_thread->gc_call_participant);
    assert(!process->main_thread->gc_call_extra_lock_depth);
    assert(process->gc_roots_size == (keep_owner ? 1u : 0u));
    assert(!os_mutex_depth(process->execution_mutex));
    assert(process->native_failed == backend_mode);
    assert(process->main_thread->native_status
           == (backend_mode ? GOAT_NATIVE_BAD_REQUEST : GOAT_NATIVE_OK));
    if (exception_mode) {
        object_t *value = process->main_thread->exception.value;
        assert(value);
        string_value_t text = value->vtbl->to_string_notation(value);
        assert(text.length == 4 && !memcmp(text.data, U"[42]", 4 * sizeof(gchar_t)));
        FREE_STRING(text);
    }
    resource_cleanup_batch_t batch = {0};
    if (keep_owner) {
        assert(owner == saved && control && !atomic_load(&closes));
        /* Explicit test-host release after run, not general host reentry support. */
        process_execution_enter(process);
        resource_release_scope_t scope = {0};
        enter_resource_release_scope(&scope, process, true);
        assert(unregister_gc_root(process, saved_root));
        DECREF(saved);
        saved = NULL;
        batch = leave_resource_release_scope(&scope);
        process_execution_leave(process);
    } else if (keep_operation) {
        assert(!owner && operation.control && !atomic_load(&closes));
        end_resource_operation(&operation, &batch);
    }
    drain_resource_cleanup_batch(&batch);
    assert(join_os_thread(observer, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(observer) == OS_THREAD_OK);
    assert(atomic_load(&closes) == 1 && atomic_load(&disposals) == 1);
    assert(!owner && !control && !operation.control);
    free_bytecode(code);
    destroy_process(process);
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
