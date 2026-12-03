/** @file resource_boundary_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real bytecode workers, traced transfers and isolated native cleanup batches.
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
#include "vm/gc.h"
#include "vm/gc_protocol.h"
#include "vm/gc_stats.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

module_files_t *resource_test_module(process_t *process, string_value_t source, void **owner);
module_files_t *resource_test_initializer(process_t *, string_value_t, const gchar_t *, void **);
module_files_t *resource_test_import(process_t *,
                                     string_value_t,
                                     const gchar_t *,
                                     module_files_t **,
                                     void **,
                                     void **);
void resource_test_module_free(void *owner);

static process_t *process;
static os_mutex_t *gate;
static os_condition_t *changed;
static bool entered, permitted, sweep_case, peer_ready;
static bool forced_gc, manual_gc, native_mode, mixed_mode, pending_mode;
static bool outer_unwind, outer_later_owner;
static bool startup_mode, callback_mode, module_mode, initializer_mode, import_mode;
static unsigned callbacks, callback_closed, callback_disposed;
static const char *startup_case;
static thread_t *resource_worker;
static object_t *saved_owner;
static gc_root_handle_t saved_owner_root;
static resource_cleanup_task_t *pending_task;
static resource_cleanup_batch_t *outer_batch;
static unsigned outer_closes, outer_disposals;
static object_vtbl_t argument_vtbl;
static void (*argument_inc_ref)(object_t *);
static size_t native_entries;
static resource_operation_t operation;
static atomic_uint closes[2], disposals[2];
static uint64_t parked_collections;
static object_vtbl_t original, instrumented;

typedef struct {
    object_t *object; /* Test registry, accessed only under the model lock; not a GC root. */
    resource_control_t *control;
} owner_t;

static owner_t owners[2];

static int native_close(void *data) {
    unsigned id = *(unsigned *)data;
    if (startup_mode && !id && strcmp(startup_case, "external"))
        assert(resource_worker && !resource_worker->finished);
    if (pending_mode) {
        assert(outer_closes == ((outer_unwind || outer_later_owner) ? 1u : 0u));
        if (!outer_unwind && !outer_later_owner)
            assert(outer_batch && outer_batch->head);
    }
    assert(!os_mutex_depth(process->execution_mutex));
    assert(!os_mutex_depth(process->initialization_mutex));
    assert(atomic_fetch_add(&closes[id], 1) == 0);
    if (!id) {
        assert(lock_os_mutex(gate) == OS_THREAD_OK);
        entered = true;
        assert(broadcast_os_condition(changed) == OS_THREAD_OK);
        while (!permitted)
            assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    }
    return -17;
}

static void native_dispose(void *data) {
    unsigned id = *(unsigned *)data;
    assert(atomic_fetch_add(&disposals[id], 1) == 0);
    FREE(data);
}

static void finalize(object_t *object) {
    assert(process->draining_releases && !process->gc_collecting && !process->destroying);
    assert(os_mutex_depth(process->execution_mutex));
    owner_t *owner = owners[0].object == object ? &owners[0] : &owners[1];
    assert(owner->object == object && owner->control);
    unsigned before = atomic_load(&closes[owner == &owners[1]]);
    release_model_resource(process, &owner->control);
    assert(!owner->control && atomic_load(&closes[owner == &owners[1]]) == before);
    owner->object = NULL;
    original.finalize_last_ref(object);
}

static bool sweep(object_t *object) {
    if (((array_object_t *)object)->state == UNMARKED) {
        assert(sweep_case && process->gc_collecting && process->destruction_batch);
        unsigned id = object == owners[0].object ? 0 : 1;
        assert(owners[id].object == object);
        if (id)
            assert(atomic_load(&closes[0]) == 1);
        release_model_resource(process, &owners[id].control);
        owners[id].object = NULL;
    }
    return original.sweep(object);
}

static void release(object_t *object) {
    (void)object;
    assert(!"test resource escaped to unsupported teardown");
}

static operation_result_t make_resource(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && model_resource_cleanup_batch(process));
    assert(!configure_resource_cleanup(process, false, true));
    assert(process->resource_cleanup_enabled);
    unsigned id = thread->program_worker && thread != resource_worker ? 1 : 0;
    assert(!owners[id].object && !atomic_load(&closes[id]));
    unsigned *payload = ALLOC(sizeof(*payload));
    *payload = id;
    owners[id].control = create_resource_control(payload, native_close, native_dispose);
    assert(owners[id].control);
    object_t *object = create_array_object(process, (object_array_t){0});
    if (!original.finalize_last_ref) {
        original = *object->vtbl;
        instrumented = original;
        instrumented.finalize_last_ref = finalize;
        instrumented.sweep = sweep;
        instrumented.release = release;
    }
    object->vtbl = &instrumented;
    owners[id].object = object;
    return operation_success(object);
}

static operation_result_t explicit_close(object_t **args, uint16_t count, thread_t *thread) {
    (void)thread;
    assert(count == 1 && args[0] == owners[0].object);
    resource_cleanup_batch_t *batch = model_resource_cleanup_batch(process);
    assert(batch);
    bool first = resource_control_state(owners[0].control) == RESOURCE_OPEN;
    assert(request_resource_close(owners[0].control, batch) == first);
    return operation_success(get_null_object());
}

static operation_result_t check_open(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && owners[0].object && !atomic_load(&closes[0]));
    if (pending_mode && outer_later_owner)
        assert(outer_closes == 1 && outer_disposals == 1);
    return operation_success(get_null_object());
}

static operation_result_t check_closed(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && atomic_load(&closes[0]) == 1 && atomic_load(&closes[1]) == 1);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    assert(permitted);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return operation_success(get_null_object());
}

static operation_result_t await_cleanup(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && thread->program_worker);
    gc_participant_t *parked = NULL;
    if (sweep_case) {
        parked = gc_call_wait_begin(thread);
        assert(parked);
        peer_ready = true;
        assert(broadcast_os_condition(process->threads_changed) == OS_THREAD_OK);
    }
    size_t depth = process_execution_suspend(process);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    process_execution_resume(process, depth);
    gc_call_wait_end(parked);
    if (import_mode) {
        while (!process->initializer_park_waiters)
            assert(wait_os_condition(process->threads_changed, process->execution_mutex)
                   == OS_THREAD_OK);
    }
    if (initializer_mode) {
        assert(process->initializer_pause);
        assert(process->initialization_count == (import_mode ? 3u : 2u));
        assert(((gc_session_t *)process->gc_session)->initializers == (import_mode ? 3u : 2u));
        assert(try_lock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
        assert(unlock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
    }
    parked_collections = process->gc_statistics->explicit_collections;
    if (!forced_gc) {
        assert(!process->gc_force_boundaries && !process->gc_policy.enabled);
        assert(sweep_case || parked_collections == 0);
    }
    return operation_success(get_null_object());
}

static operation_result_t await_import(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && thread->program_worker);
    size_t depth = process_execution_suspend(process);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    process_execution_resume(process, depth);
    return operation_success(get_null_object());
}

static operation_result_t request_gc(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && (thread->program_worker || sweep_case) && process->gc_session);
    if (!thread->program_worker) {
        while (!peer_ready)
            assert(wait_os_condition(process->threads_changed, process->execution_mutex)
                   == OS_THREAD_OK);
    }
    if (manual_gc && sweep_case) {
        size_t before = process->gc_statistics->explicit_collections;
        collect_garbage(process);
        assert(process->gc_statistics->explicit_collections == before);
        assert(((gc_session_t *)process->gc_session)->requested);
    } else if (manual_gc) {
        assert(gc_session_request(process->gc_session));
    }
    return operation_success(get_null_object());
}

static operation_result_t permit_cleanup(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && thread->program_worker);
    /* Actual bytecode and GC have progressed while the first executor is parked.
       The worker has also drained its own resource without joining the first batch. */
    if (forced_gc || manual_gc)
        assert(process->gc_statistics->explicit_collections > parked_collections + 10);
    else
        assert(process->gc_statistics->explicit_collections == 0);
    if (import_mode) {
        while (!process->initializer_park_waiters)
            assert(wait_os_condition(process->threads_changed, process->execution_mutex)
                   == OS_THREAD_OK);
        assert(process->initializer_pause);
    }
    assert(atomic_load(&closes[1]) == 1 && atomic_load(&disposals[1]) == 1);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    assert(entered && !permitted);
    permitted = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return operation_success(get_null_object());
}

/* A test argument queues a preallocated native obligation during actual argument
 * capture in dynamic_call_impl, before the driver suspends its outer CALL scope.
 * It leaves the real dynamic function vtable and root-publication path intact. */
static int close_outer(void *payload) {
    (void)payload;
    assert(!os_mutex_depth(process->execution_mutex));
    assert(atomic_load(&closes[0]) == ((outer_unwind || outer_later_owner) ? 0u : 1u));
    assert(atomic_load(&disposals[0]) == ((outer_unwind || outer_later_owner) ? 0u : 1u));
    assert(!outer_closes++);
    return -23;
}

static void dispose_outer(void *payload) {
    (void)payload;
    assert(outer_closes == 1 && !outer_disposals++);
}

static void capture_argument(object_t *argument) {
    argument_inc_ref(argument);
    if (pending_task && process->main_thread->gc_call_participant) {
        outer_batch = model_resource_cleanup_batch(process);
        assert(outer_batch && !outer_batch->head);
        assert(enqueue_resource_cleanup(outer_batch, &pending_task));
    }
}

static operation_result_t pending_argument(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && !thread->program_worker && !pending_task);
    pending_task = create_resource_cleanup_task(NULL, close_outer, dispose_outer);
    assert(pending_task);
    object_t *element = create_integer_object(process, 42);
    object_t *argument = create_array_object(process, (object_array_t){&element, 1});
    DECREF(element);
    argument_vtbl = *argument->vtbl;
    argument_inc_ref = argument_vtbl.inc_ref;
    argument_vtbl.inc_ref = capture_argument;
    argument->vtbl = &argument_vtbl;
    return operation_success(argument);
}

static uint32_t GOAT_NATIVE_CALL invoke(const goat_native_continuation_context_t *context,
                                        uint32_t pc) {
    if (pending_mode) {
        assert(outer_batch && outer_batch->head && !pending_task && !outer_closes);
        assert(!model_resource_cleanup_batch(process));
    }
    if (startup_mode) {
        for (thread_t *t = process->main_thread->next; t != process->main_thread; t = t->next)
            if (t->native_attempts)
                resource_worker = t;
        assert(resource_worker && resource_worker->program_worker);
    }
    ++native_entries; /* Only the resource producer's functions are bound. */
    for (;;) {
        uint32_t next;
        uint32_t status = context->step(context->state, pc, &next);
        if (status != GOAT_NATIVE_CONTINUE)
            return status;
        pc = next;
    }
}

static void bind_drivers(bytecode_t *code) {
    if (!native_mode && !mixed_mode)
        return;
    assert(code->function_count > 2);
    /* The first two functions belong to the independent VM peer. Snapshot tests
       bind all constructors in native mode and only the last constructor in mixed mode. */
    for (size_t i = mixed_mode ? code->function_count - 1 : 2; i < code->function_count; ++i) {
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
        release_native_function_descriptor(descriptor);
    }
}

static operation_result_t begin_operation(object_t **args, uint16_t count, thread_t *thread) {
    (void)thread;
    assert(count == 1 && args[0] == owners[0].object);
    size_t depth = process_execution_suspend(process);
    assert(begin_resource_operation(owners[0].control, &operation));
    process_execution_resume(process, depth);
    return operation_success(get_null_object());
}

static operation_result_t end_operation(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && !owners[0].object && operation.control && !atomic_load(&closes[0]));
    end_resource_operation(&operation, model_resource_cleanup_batch(process));
    return operation_success(get_null_object());
}

static operation_result_t startup_builtin(object_t **args, uint16_t count, thread_t *thread) {
    assert(startup_mode && thread->program_worker && model_resource_cleanup_batch(process));
    resource_worker = thread;
    object_t *r;
    if (count) {
        assert(count == 1 && args[0] == owners[0].object);
        r = args[0]; /* static_call, not this callback, owns the argument. */
    } else {
        r = make_resource(NULL, 0, thread).value;
    }
    if (!strcmp(startup_case, "external")) {
        saved_owner = r;
        INCREF(r);
        saved_owner_root = register_gc_root(process, r);
        assert(saved_owner_root.serial);
    }
    if (!strcmp(startup_case, "operation"))
        begin_operation(&r, 1, thread);
    if (!strcmp(startup_case, "explicit")) {
        explicit_close(&r, 1, thread);
        explicit_close(&r, 1, thread);
    }
    if (!count)
        DECREF(r);
    if (!strcmp(startup_case, "operation"))
        end_operation(NULL, 0, thread);
    assert(!atomic_load(&closes[0])); /* No I/O while callback C locals are live. */
    object_t *value = create_integer_object(process, 42);
    object_t *result = create_array_object(process, (object_array_t){&value, 1});
    DECREF(value);
    return !strcmp(startup_case, "exception") || !strcmp(startup_case, "argument-exception")
               ? operation_exception(result)
               : operation_success(result);
}

static operation_result_t release_saved_owner(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && saved_owner && saved_owner_root.serial);
    assert(unregister_gc_root(process, saved_owner_root));
    DECREF(saved_owner);
    saved_owner = NULL;
    saved_owner_root = (gc_root_handle_t){0};
    return operation_success(get_null_object());
}

static int callback_close(void *data) {
    assert(!os_mutex_depth(process->execution_mutex));
    ++callback_closed;
    return -23;
}

static void callback_dispose(void *data) {
    ++callback_disposed;
}

static operation_result_t callback_builtin(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 1 || count == 3);
    context_t *caller = thread->context;
    instr_index_t pc = thread->instr_id;
    size_t execution_depth = os_mutex_depth(process->execution_mutex);
    size_t initializer_depth = os_mutex_depth(process->initialization_mutex);
    size_t blocked = ((gc_participant_t *)thread->gc_call_participant)->blocked;
    unsigned before = callback_closed;
    resource_cleanup_batch_t *outer = model_resource_cleanup_batch(process);
    resource_cleanup_task_t *task =
        create_resource_cleanup_task(NULL, callback_close, callback_dispose);
    assert(enqueue_resource_cleanup(outer, &task));
    resource_cleanup_task_t *first = outer->head;
    object_t *temporary = create_array_object(process, (object_array_t){0});
    object_t *number = create_integer_object(process, 12345);
    operation_result_t inserted = insert_array_elements(temporary, 0, &number, 1);
    DECREF(number);
    assert(!inserted.is_exception);
    DECREF(inserted.value);
    assert(!thread->exception.value);
    object_t *saved_exception = create_array_object(process, (object_array_t){0});
    thread->exception.value = saved_exception;
    exception_t failure = {0};
    object_t *result = vm_call_callback(thread,
                                        args[0],
                                        count == 3 ? args[1] : NULL,
                                        count == 3 ? args + 2 : NULL,
                                        count == 3 ? 1 : 0,
                                        &temporary,
                                        1,
                                        &failure);
    /* Last-owner cleanup must finish before this C frame resumes, not merely
       before the following Goat instruction. Kept owners deliberately defer it. */
    if (!owners[0].object)
        assert(atomic_load(&closes[0]) == 1 && atomic_load(&disposals[0]) == 1);
    assert(thread->exception.value == saved_exception);
    clear_exception(&thread->exception);
    /* Peer root registrations may change during cleanup; final run checks zero roots. */
    assert(thread->context == caller && thread->instr_id == pc);
    assert(((gc_participant_t *)thread->gc_call_participant)->blocked == blocked);
    assert(os_mutex_depth(process->execution_mutex) == execution_depth && thread->callback_ready);
    assert(os_mutex_depth(process->initialization_mutex) == initializer_depth);
    assert(model_resource_cleanup_batch(process) == outer && outer->head == first);
    /* A nested callback can finish its package, but not this frame's task. */
    assert(callback_closed >= before && callback_closed < callbacks + 1);
    ++callbacks;
    object_array_t values = get_array_elements(temporary);
    assert(values.size == 1 && get_object_integer_value(values.items[0]).value == 12345);
    DECREF(temporary);
    if (result)
        return operation_success(result);
    assert(failure.value);
    clear_exception(&thread->exception);
    thread->exception = failure;
    INCREF(failure.value);
    return (operation_result_t){failure.value, true, failure.trace};
}

static void deferred(node_t *node, code_builder_t *builder, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, builder, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        deferred(get_node_child(node, i), builder, data);
}

static module_file_t *host_file;
static bool host_checked, host_indirect;

static operation_result_t check_host(object_t **args, uint16_t count, thread_t *thread) {
    process_t *p = thread->process;
    assert(!count && os_mutex_depth(p->execution_mutex) == 3);
    assert(os_mutex_depth(p->initialization_mutex) == (host_indirect ? 1u : 0u));
    assert(thread->initialization_depth == (host_indirect ? 1u : 0u));
    assert(!thread->gc_initialization_depth);
    assert(!model_resource_cleanup_batch(p));
    context_t *context = thread->context;
    instr_index_t pc = thread->instr_id;
    size_t roots = p->gc_roots_size;
    assert(run_module_file(p, host_file) != 0);
    assert(thread->context == context && thread->instr_id == pc && !thread->exception.value);
    assert(os_mutex_depth(p->execution_mutex) == 3 && p->gc_roots_size == roots);
    host_checked = true;
    return operation_success(get_null_object());
}

static void recursive_host(void) {
    size_t baseline = get_allocated_memory_size();
    process_t *p = create_process();
    void *owner = NULL;
    static const gchar_t text[] = U"checkHost();";
    module_files_t *files =
        resource_test_module(p,
                             (string_value_t){text, sizeof(text) / sizeof(*text) - 1, false},
                             &owner);
    host_file = module_files_main(files);
    if (!host_indirect)
        assert(prepare_process_launch(p, module_files_identity(files), 0, "/resource/main.goat"));
    static const builtin_function_t descriptor = {.name = U"checkHost", .execute = check_host};
    static builtin_function_object_t storage;
    static object_static_string_t key;
    assert(create_object_property(module_file_scope(host_file),
                                  get_static_string_object(&key, descriptor.name),
                                  get_builtin_function_object(&storage, &descriptor),
                                  true)
           == MSTAT_OK);
    process_execution_enter(p);
    assert(configure_resource_cleanup(p, true, true));
    assert(configure_gc_boundaries(p, true, true));
    assert(run_module_file(p, host_file) == 0 && host_checked);
    assert(os_mutex_depth(p->execution_mutex) == 1 && !os_mutex_depth(p->initialization_mutex));
    assert(!p->gc_session && !p->execution && !p->gc_roots_size);
    assert(!model_resource_cleanup_batch(p));
    process_execution_leave(p);
    destroy_process(p);
    resource_test_module_free(owner);
    assert(get_allocated_memory_size() == baseline);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "module-host") || !strcmp(argv[1], "module-host-indirect")) {
        host_indirect = !strcmp(argv[1], "module-host-indirect");
        recursive_host();
        return 0;
    }
    const char *selection = argv[1];
    import_mode = !strncmp(selection, "import-", 7);
    if (import_mode)
        selection += 7;
    initializer_mode = !strncmp(selection, "initializer-", 12);
    if (initializer_mode)
        selection += 12;
    module_mode = initializer_mode || !strncmp(selection, "module-", 7);
    if (module_mode && !initializer_mode)
        selection += 7;
    callback_mode = !strncmp(selection, "callback-", 9);
    if (callback_mode)
        selection += 9;
    startup_mode = !strncmp(selection, "startup-", 8);
    if (startup_mode)
        selection += 8;
    pending_mode = !strncmp(selection, "pending-", 8);
    if (pending_mode)
        selection += 8;
    native_mode = !strncmp(selection, "native-", 7);
    mixed_mode = !strncmp(selection, "mixed-", 6);
    if (native_mode || mixed_mode)
        selection += native_mode ? 7 : 6;
    const char *mode = strchr(selection, '-');
    assert(mode);
    ++mode;
    forced_gc = !strncmp(selection, "forced-", 7);
    manual_gc = !strncmp(selection, "manual-", 7);
    assert(forced_gc || manual_gc || !strncmp(selection, "passive-", 8));
    sweep_case = !strcmp(mode, "sweep");
    size_t baseline = get_allocated_memory_size();
    process = create_process();
    assert(process);
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&changed) == OS_THREAD_OK);
    gc_stats_t stats;
    assert(!configure_resource_cleanup(process, true, true));
    process_execution_enter(process);
    assert(!process->resource_cleanup_enabled);
    assert(!configure_resource_cleanup(process, true, false));
    assert(!process->resource_cleanup_enabled);
    assert(configure_resource_cleanup(process, true, true));
    assert(configure_resource_cleanup(process, false, false));
    assert(!process->resource_cleanup_enabled);
    assert(configure_resource_cleanup(process, true, true));
    assert(configure_gc_boundaries(process, forced_gc, true));
    assert(!process->gc_policy.enabled);
    assert(configure_gc_statistics(process, &stats));
    assert(!model_resource_cleanup_batch(process));
    process_execution_leave(process);
    const builtin_function_t functions[] = {
        {.name = U"awaitImport", .execute = await_import},
        {.name = U"resource", .execute = make_resource},
        {.name = U"closeResource", .execute = explicit_close, .min_args = 1},
        {.name = U"checkOpen", .execute = check_open},
        {.name = U"checkClosed", .execute = check_closed},
        {.name = U"awaitCleanup", .execute = await_cleanup, .reviewed_callback = sweep_case},
        {.name = U"permitCleanup", .execute = permit_cleanup},
        {.name = U"requestGC", .execute = request_gc},
        {.name = U"beginOperation", .execute = begin_operation, .min_args = 1},
        {.name = U"endOperation", .execute = end_operation},
        {.name = U"pendingArgument", .execute = pending_argument},
        {.name = U"startup", .execute = startup_builtin},
        {.name = U"releaseSaved", .execute = release_saved_owner},
        {.name = U"callback", .execute = callback_builtin, .reviewed_callback = true}};
    builtin_function_object_t storage[14] = {0};
    object_static_string_t keys[14] = {0};
    for (size_t i = 0; i < 14; ++i)
        assert(create_object_property(process->main_thread->context->data,
                                      get_static_string_object(&keys[i], functions[i].name),
                                      get_builtin_function_object(&storage[i], &functions[i]),
                                      true)
               == MSTAT_OK);
    const gchar_t *body;
    string_value_t specialized = {0};
    bool uncaught = !strcmp(mode, "uncaught") || !strcmp(mode, "direct-uncaught");
    startup_case = mode;
    outer_unwind = !strncmp(mode, "direct-", 7);
    outer_later_owner = !strcmp(mode, "retained") || !strcmp(mode, "external");
    if (sweep_case)
        body = U"requestGC();var f=func(){var r=resource();var a=[r];r.push(a);};"
               U"f();requestGC();checkClosed();";
    else if (!strncmp(mode, "operator-", 9)) {
        const char *kind = mode + 9;
        const gchar_t *key = U"+";
        const gchar_t *handler = U"var r=resource();return [this.value[0]+arg[0]];";
        const gchar_t *after = U"var v=obj+[1];checkClosed();if(v[0]!=42)throw 1;";
        if (!strcmp(kind, "exception")) {
            handler = U"var r=resource();throw [this.value[0]+arg[0]];";
            after = U"var caught=false;try{obj+[1];}catch(e){checkClosed();"
                    U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
        } else if (!strcmp(kind, "retained")) {
            handler = U"return resource();";
            after = U"var kept=obj+[1];checkOpen();kept=null;checkClosed();";
        } else if (!strcmp(kind, "external")) {
            handler = U"saved=resource();return [this.value[0]+arg[0]];";
            after = U"var v=obj+[1];checkOpen();saved=null;checkClosed();"
                    U"if(v[0]!=42)throw 1;";
        } else if (!strcmp(kind, "operation")) {
            handler = U"var r=resource();beginOperation(r);r=null;endOperation();"
                      U"return [this.value[0]+arg[0]];";
        } else if (!strcmp(kind, "explicit")) {
            handler = U"var r=resource();closeResource(r);checkClosed();closeResource(r);"
                      U"return [this.value[0]+arg[0]];";
        } else if (!strcmp(kind, "bool")) {
            key = U"<";
            handler = U"var r=resource();return this.value[0]+arg[0]==42;";
            after = U"if(!(obj<[1]))throw 1;checkClosed();";
        } else if (!strcmp(kind, "invalid")) {
            key = U"<";
            after = U"var caught=false;try{obj<[1];}catch(e){checkClosed();caught=true;}"
                    U"if(!caught)throw 2;";
        } else if (!strcmp(kind, "discard")) {
            key = U"[]=";
            handler = U"if(this.value[0]!=41||arg[0]!=1||value[0]!=42)throw 1;"
                      U"return resource();";
            after = U"obj[[1]]=[42];checkClosed();";
        } else if (!strcmp(kind, "unary")) {
            key = U"-";
            handler = U"var r=resource();return [this.value[0]+1];";
            after = U"var v=-obj;checkClosed();if(v[0]!=42)throw 1;";
        } else if (!strcmp(kind, "negated")) {
            key = U"!=";
            handler = U"var r=resource();return this.value[0]+arg[0]!=42;";
            after = U"if(!(obj==[1]))throw 1;checkClosed();";
        } else
            assert(!strcmp(kind, "return"));
        /* Remove the selected callable from its object before the delayed close. */
        string_value_t removed = format_string(U"this[\"%s\"]=null;", key);
        specialized = format_string(U"var f=func(){var saved=null;var obj={var value=[41];};"
                                    U"obj[\"%s\"]=func(arg,value){%s%s};%s};f();",
                                    key,
                                    !strcmp(kind, "discard") ? U"" : removed.data,
                                    handler,
                                    after);
        FREE_STRING(removed);
        body = specialized.data;
    } else if (startup_mode) {
        if (native_mode)
            body = !strcmp(mode, "return")
                       ? U"var f=func(){var r=resource();return [42];};var u=spawn(f);"
                         U"var v=join(u);checkClosed();if(v[0]!=42)throw 1;"
                       : U"var f=func(){var r=resource();throw [42];};var u=spawn(f);"
                         U"var caught=false;try{join(u);}catch(e){checkClosed();"
                         U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
        else if (!strcmp(mode, "external"))
            body = U"var u=spawn(startup);var v=join(u);checkOpen();releaseSaved();"
                   U"checkClosed();if(v[0]!=42)throw 1;";
        else if (!strcmp(mode, "exception") || !strcmp(mode, "argument-exception"))
            body = !strcmp(mode, "exception")
                       ? U"var u=spawn(startup);var caught=false;try{join(u);}catch(e){"
                         U"checkClosed();if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;"
                       : U"var u=spawn(startup,resource());var caught=false;try{join(u);}catch(e){"
                         U"checkClosed();if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
        else
            body = !strcmp(mode, "argument")
                       ? U"var u=spawn(startup,resource());var "
                         U"v=join(u);checkClosed();if(v[0]!=42)throw 1;"
                       : U"var u=spawn(startup);var v=join(u);checkClosed();if(v[0]!=42)throw 1;";
    } else if (pending_mode) {
        assert(native_mode || mixed_mode);
        if (!strcmp(mode, "return"))
            body = U"var f=func(arg){var r=resource();return arg;};"
                   U"var v=f(pendingArgument());checkClosed();if(v[0]!=42)throw 1;";
        else if (!strcmp(mode, "operation"))
            body = U"var f=func(arg){var r=resource();beginOperation(r);r=null;"
                   U"endOperation();return arg;};var v=f(pendingArgument());"
                   U"checkClosed();if(v[0]!=42)throw 1;";
        else if (!strcmp(mode, "method"))
            body = U"var obj={var value=[0];var f=func(arg){var r=resource();"
                   U"return [this.value[0]+arg[0]];};};var v=obj.f(pendingArgument());"
                   U"checkClosed();if(v[0]!=42)throw 1;";
        else if (!strcmp(mode, "retained"))
            body = U"var f=func(arg){return resource();};var kept=f(pendingArgument());"
                   U"checkOpen();kept=null;checkClosed();";
        else if (!strcmp(mode, "external"))
            body = U"var kept=null;var f=func(arg){kept=resource();};f(pendingArgument());"
                   U"checkOpen();kept=null;checkClosed();";
        else if (outer_unwind && uncaught)
            body = U"var f=func(arg){var r=resource();throw [42];};f(pendingArgument());";
        else if (uncaught)
            body = U"var g=func(){var r=resource();throw [42];};"
                   U"var f=func(arg){g();};f(pendingArgument());";
        else {
            assert(!strcmp(mode, "exception") || !strcmp(mode, "direct-exception"));
            body = outer_unwind
                       ? U"var f=func(arg){var r=resource();throw [42];};var caught=false;"
                         U"try{f(pendingArgument());}catch(e){checkClosed();"
                         U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;"
                       : U"var g=func(){var r=resource();throw [42];};var f=func(arg){g();};"
                         U"var caught=false;try{f(pendingArgument());}catch(e){checkClosed();"
                         U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
        }
    } else if (!strcmp(mode, "return"))
        body = U"var f=func(){var r=resource();return [42];};var "
               U"v=f();checkClosed();if(v[0]!=42)throw 1;";
    else if (!strcmp(mode, "nested"))
        body = U"var g=func(){var r=resource();return [42];};var f=func(){var "
               U"v=g();checkClosed();return v;};var v=f();if(v[0]!=42)throw 1;";
    else if (!strcmp(mode, "retained"))
        body =
            U"var f=func(){return resource();};var kept=f();checkOpen();kept=null;checkClosed();";
    else if (!strcmp(mode, "external"))
        body = U"var kept=null;var "
               U"f=func(){kept=resource();};f();checkOpen();kept=null;checkClosed();";
    else if (!strcmp(mode, "explicit"))
        body = U"var "
               U"f=func(){var "
               U"kept=resource();closeResource(kept);checkClosed();closeResource(kept);kept=null;"
               U"checkClosed();};f();";
    else if (!strcmp(mode, "snapshot"))
        body = U"var f=func(){const A={var init=func(){this.value=[42];};};"
               U"const B={const init=func(){A.init=null;var r=resource();};};"
               U"var obj=[A,B]->{};checkClosed();if(obj.value[0]!=42)throw 1;};f();";
    else if (!strcmp(mode, "constructor-exception"))
        body = U"var f=func(){const P={const init=func(){var r=resource();throw [42];};};"
               U"P->{};};var caught=false;try{f();}catch(e){checkClosed();"
               U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
    else if (!strcmp(mode, "constructor-discard"))
        body = U"var f=func(){const P={const init=func(){this.value=[42];return resource();};};"
               U"var obj=P->{};checkClosed();if(obj.value[0]!=42)throw 1;};f();";
    else if (!strcmp(mode, "constructor-operation"))
        body = U"var f=func(){const P={const init=func(){this.value=[42];var r=resource();"
               U"beginOperation(r);r=null;endOperation();};};"
               U"var obj=P->{};checkClosed();if(obj.value[0]!=42)throw 1;};f();";
    else if (!strcmp(mode, "constructor-external"))
        body =
            U"var f=func(){var holder={var saved=null;};const P={const init=func(){this.value=[42];"
            U"holder.saved=resource();};};var "
            U"obj=P->{};checkOpen();holder.saved=null;checkClosed();"
            U"if(obj.value[0]!=42)throw 1;};f();";
    else if (!strcmp(mode, "pending-return"))
        body = U"var f=func(){try{return [42];}finally{var r=resource();r=null;"
               U"checkClosed();}};var v=f();if(v[0]!=42)throw 1;";
    else if (!strcmp(mode, "pending-throw"))
        body = U"var f=func(){try{throw [42];}finally{var r=resource();r=null;"
               U"checkClosed();}};var caught=false;try{f();}catch(e){"
               U"if(e[0]!=42)throw 1;caught=true;}if(!caught)throw 2;";
    else if (!strcmp(mode, "method"))
        body = U"var obj={var value=[41];var f=func(arg){var r=resource();return "
               U"[this.value[0]+arg[0]];};};var v=obj.f([1]);checkClosed();if(v[0]!=42)throw 1;";
    else if (!strcmp(mode, "operation"))
        body = U"var f=func(){var r=resource();beginOperation(r);r=null;endOperation();return "
               U"[42];};var v=f();checkClosed();if(v[0]!=42)throw 1;";
    else if (uncaught)
        body = U"var g=func(){throw [42];};var f=func(){var r=resource();g();};f();";
    else {
        assert(!strcmp(mode, "exception") || !strcmp(mode, "finally"));
        body = !strcmp(mode, "finally")
                   ? U"var g=func(){throw [42];};var f=func(){var r=resource();g();};var "
                     U"caught=false;try{try{f();}finally{checkClosed();}}catch(e){if(e[0]!=42)"
                     U"throw 1;caught=true;}if(!caught)throw 2;"
                   : U"var g=func(){throw [42];};var f=func(){var r=resource();g();};var "
                     U"caught=false;try{f();}catch(e){checkClosed();if(e[0]!=42)throw "
                     U"1;caught=true;}if(!caught)throw 2;";
    }
    if (callback_mode && !strcmp(mode, "method"))
        body = U"var obj={var value=[41];var f=func(arg){var r=resource();return "
               U"[this.value[0]+arg[0]];};};var "
               U"v=callback(obj.f,obj,[1]);checkClosed();if(v[0]!=42)throw 1;";
    string_builder_t rewritten;
    init_string_builder(&rewritten, 0);
    if (callback_mode) {
        for (size_t i = 0; body[i]; ++i) {
            if ((body[i] == U'f' || body[i] == U'g') && body[i + 1] == U'('
                && body[i + 2] == U')') {
                if (body[i] == U'f')
                    append_static_string(&rewritten, U"callback(f)");
                else
                    append_static_string(&rewritten, U"callback(g)");
                i += 2;
            } else {
                gchar_t one[] = {body[i], 0};
                append_static_string(&rewritten, one);
            }
        }
        body = rewritten.data;
    }
    string_value_t source =
        format_string(U"var peerResource=func(){var r=resource();%s};"
                      U"var t=spawn(func(){awaitCleanup();var i=0;while(i<100){var "
                      U"a=[];a.push(a);requestGC();i+=1;}peerResource();%spermitCleanup();});%s%s",
                      sweep_case ? U"var a=[r];r.push(a);" : U"",
                      sweep_case ? U"requestGC();" : U"",
                      body,
                      uncaught ? U"" : U"join(t);");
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
    void *module_owner = NULL, *dependency_owner = NULL;
    module_files_t *dependency = NULL;
    module_files_t *files = NULL;
    if (module_mode) {
        if (initializer_mode) {
            string_value_t main_source = format_string(
                U"var peerResource=func(){var r=resource();};"
                U"var t=spawn(func(){awaitCleanup();var i=0;while(i<100){var "
                U"a=[];a.push(a);requestGC();i+=1;}peerResource();permitCleanup();});"
                U"%s%s%s",
                import_mode ? U"var observer=spawn(func(){awaitImport();try{return import "
                              U"\"main@0\";}catch(e){return e;}});"
                            : U"",
                import_mode ? (uncaught ? U"var entry=func(){var failure=null;try{import "
                                          U"\"main@0\";}catch(e){failure=e;}try{import "
                                          U"\"main@0\";}catch(e){if(e!=failure)throw 9;throw "
                                          U"e;}};callback(entry);"
                                        : U"var entry=func(){import \"main@0\";import "
                                          U"\"main@0\";};callback(entry);")
                            : U"include \"init.goat\";",
                uncaught ? U"" : U"join(t);");
            files = import_mode
                        ? resource_test_import(process,
                                               main_source,
                                               body,
                                               &dependency,
                                               &module_owner,
                                               &dependency_owner)
                        : resource_test_initializer(process, main_source, body, &module_owner);
            FREE_STRING(main_source);
        } else
            files = resource_test_module(process, source, &module_owner);
        assert(files);
        assert(prepare_process_launch(process,
                                      module_files_identity(files),
                                      0,
                                      "/resource/main.goat"));
        for (size_t file = 0;
             file < module_files_count(files) + (dependency ? module_files_count(dependency) : 0);
             ++file)
            for (size_t i = 0; i < 14; ++i)
                assert(
                    create_object_property(
                        module_file_scope(
                            file < module_files_count(files)
                                ? module_files_get(files, file)
                                : module_files_get(dependency, file - module_files_count(files))),
                        get_static_string_object(&keys[i], functions[i].name),
                        get_builtin_function_object(&storage[i], &functions[i]),
                        true)
                    == MSTAT_OK);
        free_bytecode(code);
        code = module_file_bytecode(module_files_main(files));
    }
    FREE(rewritten.data);
    FREE_STRING(specialized);
    FREE_STRING(source);
    bind_drivers(code);
    assert((module_mode ? run_module_file(process, module_files_main(files)) : run(process, code))
           == (uncaught ? 1 : 0));
    if (initializer_mode) {
        for (size_t i = 0; i < module_files_count(files); ++i)
            assert(module_file_state(module_files_get(files, i))
                   == (uncaught ? MODULE_FILE_FAILED : MODULE_FILE_INITIALIZED));
    }
    if (dependency) {
        for (size_t i = 0; i < module_files_count(dependency); ++i)
            assert(module_file_state(module_files_get(dependency, i))
                   == (uncaught ? MODULE_FILE_FAILED : MODULE_FILE_INITIALIZED));
    }
    assert(!os_mutex_depth(process->execution_mutex));
    assert(!os_mutex_depth(process->initialization_mutex));
    assert(!process->initializer_pause && !process->initialization_count
           && !process->initializing_file && !process->initialization_waiters);
    assert(!process->main_thread->initialization_depth);
    assert(!process->main_thread->gc_initialization_depth);
    assert(
        native_entries
        == (startup_mode && native_mode ? resource_worker : process->main_thread)->native_attempts);
    assert(!saved_owner && !saved_owner_root.serial);
    assert(!process->gc_roots_size);
    for (thread_t *t = process->main_thread;;) {
        assert(!t->gc_call_participant && !t->gc_call_extra_lock_depth && !t->callback_ready);
        t = t->next;
        if (t == process->main_thread)
            break;
    }
    if (native_mode || mixed_mode)
        assert(native_entries > 0);
    assert(!operation.control);
    if (callback_mode || import_mode)
        assert(callbacks && callback_closed == callbacks && callback_disposed == callbacks);
    if (pending_mode)
        assert(!pending_task && outer_closes == 1 && outer_disposals == 1);
    if (uncaught) {
        assert(process->main_thread->exception.value);
        string_value_t value = process->main_thread->exception.value->vtbl->to_string_notation(
            process->main_thread->exception.value);
        assert(value.length == 4 && !memcmp(value.data, U"[42]", 4 * sizeof(gchar_t)));
        FREE_STRING(value);
    }
    assert(atomic_load(&closes[0]) == 1 && atomic_load(&closes[1]) == 1);
    assert(atomic_load(&disposals[0]) == 1 && atomic_load(&disposals[1]) == 1);
    assert(!owners[0].object && !owners[1].object);
    if (!module_mode)
        free_bytecode(code);
    destroy_process(process);
    resource_test_module_free(module_owner);
    resource_test_module_free(dependency_owner);
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
