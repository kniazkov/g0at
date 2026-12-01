/** @file resource_native_failure_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Terminal continuation cleanup uses native progress, never a stopped Goat worker.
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
static bool entered, permitted, armed, cancel_mode, backend_mode, exception_mode;
static bool keep_owner, keep_operation, descriptor_mode;
static const char *scenario;
static bool pending_mode;
static unsigned pending_closes, pending_disposals;
static resource_cleanup_task_t *pending_task;
static object_vtbl_t argument_vtbl;
static void (*argument_inc_ref)(object_t *);

static int close_pending(void *payload) {
    (void)payload;
    assert(!os_mutex_depth(process->execution_mutex));
    assert(process->native_failed || process->exit_requested);
    assert(!pending_closes++);
    return -23;
}

static void dispose_pending(void *payload) {
    (void)payload;
    assert(pending_closes == 1 && !pending_disposals++);
}

static void capture_argument(object_t *argument) {
    argument_inc_ref(argument);
    if (pending_task && process->main_thread->gc_call_participant) {
        resource_cleanup_batch_t *batch = model_resource_cleanup_batch(process);
        assert(batch && !batch->head);
        assert(enqueue_resource_cleanup(batch, &pending_task));
    }
}

static operation_result_t pending_argument(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && !thread->program_worker && !pending_task);
    pending_task = create_resource_cleanup_task(NULL, close_pending, dispose_pending);
    assert(pending_task);
    object_t *argument = create_array_object(process, (object_array_t){0});
    argument_vtbl = *argument->vtbl;
    argument_inc_ref = argument_vtbl.inc_ref;
    argument_vtbl.inc_ref = capture_argument;
    argument->vtbl = &argument_vtbl;
    return operation_success(argument);
}

static unsigned entries, effects;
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
    assert(process->native_failed || process->exit_requested);
    if (!keep_owner && !keep_operation) {
        gc_session_t *session = process->gc_session;
        assert(session && session->participants);
        for (gc_participant_t *p = session->participants; p; p = p->next)
            assert(p->published && !p->blocked);
        assert(gc_session_request(session));
        /* Stop still refuses GC; do not make teardown depend on collecting or
           on running another Goat instruction after a terminal native error. */
        assert(gc_session_poll(session) == GC_DEFERRED);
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
    (void)thread;
    assert(!count && owner);
    ++effects;
    armed = true;
    if (cancel_mode) {
        process->exit_requested = true;
        process->exit_code = 7;
        process->native_failed = backend_mode;
    }
    return operation_success(get_null_object());
}

static uint32_t GOAT_NATIVE_CALL invoke(const goat_native_continuation_context_t *context,
                                        uint32_t pc) {
    ++entries;
    for (;;) {
        uint32_t next;
        uint32_t result = context->step(context->state, pc, &next);
        if (result != GOAT_NATIVE_CONTINUE) {
            if (exception_mode) {
                assert(result == GOAT_NATIVE_EXCEPTION);
                return GOAT_NATIVE_FAILED;
            }
            return result;
        }
        if (armed && !exception_mode) {
            if (!strcmp(scenario, "pc"))
                return context->step(context->state, UINT32_MAX, &next);
            if (!strcmp(scenario, "null-next"))
                return context->step(context->state, next, NULL);
            if (!strcmp(scenario, "complete"))
                return GOAT_NATIVE_COMPLETE; /* Frame is still live. */
            if (!strcmp(scenario, "outcome"))
                return UINT32_MAX;
            if (!strcmp(scenario, "bad-request")) {
                process->main_thread->native_status = GOAT_NATIVE_BAD_REQUEST;
                return GOAT_NATIVE_FAILED;
            }
            return GOAT_NATIVE_FAILED;
        }
        pc = next;
    }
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
    scenario = strchr(selection, '-');
    assert(scenario);
    ++scenario;
    keep_owner = !strncmp(selection, "owner-", 6);
    keep_operation = !strncmp(selection, "operation-", 10);
    descriptor_mode = !strcmp(scenario, "descriptor");
    cancel_mode = !strcmp(scenario, "cancel") || !strcmp(scenario, "cancel-backend");
    backend_mode = !strcmp(scenario, "cancel-backend");
    exception_mode = !strcmp(scenario, "exception");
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
        {.name = U"pendingArgument", .execute = pending_argument}};
    builtin_function_object_t storage[3] = {0};
    object_static_string_t keys[3] = {0};
    for (size_t i = 0; i < 3; ++i)
        assert(create_object_property(process->main_thread->context->data,
                                      get_static_string_object(&keys[i], functions[i].name),
                                      get_builtin_function_object(&storage[i], &functions[i]),
                                      true)
               == MSTAT_OK);
    /* Two suspended native frames make terminal unwinding cross a nested CALL.
       Descriptor rejection instead destroys a frame owning its actual argument. */
    string_value_t source =
        pending_mode
            ? (descriptor_mode
                   ? STATIC_STRING(
                         U"var f=func(r,arg){throw 99;};f(resource(),pendingArgument());throw 100;")
                   : STATIC_STRING(
                         U"var g=func(){var r=resource();arm();throw [42];};"
                         U"var f=func(arg){g();throw 99;};f(pendingArgument());throw 100;"))
            : (descriptor_mode ? STATIC_STRING(U"var f=func(r){throw 99;};f(resource());throw 100;")
                               : STATIC_STRING(U"var g=func(){var r=resource();arm();throw [42];};"
                                               U"var f=func(){g();throw 99;};f();throw 100;"));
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
    for (size_t i = 0; i < code->function_count; ++i) {
        const bytecode_function_t *f = &code->functions[i];
        uint32_t end = (uint32_t)code->instructions_count;
        for (size_t j = 0; j < code->function_count; ++j)
            if (code->functions[j].body > f->body && code->functions[j].body < end)
                end = code->functions[j].body;
        goat_native_continuation_entry_t entry = {.function_id = f->id,
                                                  .function_instruction = f->instruction,
                                                  .first_instruction = f->body,
                                                  .instruction_count = end - f->body,
                                                  .invoke = invoke};
        native_function_descriptor_t *descriptor =
            create_native_continuation_descriptor(&entry, NULL, NULL);
        assert(descriptor && bind_bytecode_native_function(code, f->instruction, descriptor));
        if (descriptor_mode) {
            /* Fault injection after binding: production validation rejects this.
               Exercise the defensive VM guard with an argument already captured. */
            goat_native_continuation_entry_t *owned =
                (goat_native_continuation_entry_t *)get_native_function_continuation(descriptor);
            owned->invoke = NULL;
        }
        release_native_function_descriptor(descriptor);
    }
    os_thread_t *observer;
    assert(create_os_thread(&observer, peer, NULL, 0) == OS_THREAD_OK);
    context_t *entry_context = process->main_thread->context;
    assert(run(process, code) == (cancel_mode && !backend_mode ? 7 : 1));
    assert(entries == (descriptor_mode ? 0u : 2u));
    assert(effects == (descriptor_mode ? 0u : 1u));
    if (pending_mode)
        assert(!pending_task && pending_closes == 1 && pending_disposals == 1);
    assert(process->main_thread->native_attempts == entries);
    assert(process->main_thread->native_retries == 0);
    assert(!process->gc_session && !process->execution);
    assert(process->main_thread->context == entry_context);
    assert(!process->main_thread->gc_call_participant);
    assert(!process->main_thread->gc_call_extra_lock_depth);
    assert(process->gc_roots_size == (keep_owner ? 1u : 0u));
    assert(!os_mutex_depth(process->execution_mutex));
    assert(process->native_failed == (!cancel_mode || backend_mode));
    if (cancel_mode && !backend_mode)
        assert(process->main_thread->native_status == GOAT_NATIVE_OK);
    else
        assert(process->main_thread->native_status == GOAT_NATIVE_BAD_REQUEST);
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
