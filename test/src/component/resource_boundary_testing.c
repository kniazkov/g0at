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
#include "model/resource_release.h"
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/gc_stats.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static process_t *process;
static os_mutex_t *gate;
static os_condition_t *changed;
static bool entered, permitted;
static bool forced_gc, manual_gc;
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
    assert(!os_mutex_depth(process->execution_mutex));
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
    /* This test owner is not enabled on sweep/teardown paths (#708). */
    assert(((array_object_t *)object)->state != UNMARKED);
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
    unsigned id = thread->program_worker ? 1 : 0;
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
    size_t depth = process_execution_suspend(process);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    process_execution_resume(process, depth);
    parked_collections = process->gc_statistics->explicit_collections;
    if (!forced_gc) {
        assert(!process->gc_force_boundaries && !process->gc_policy.enabled);
        assert(parked_collections == 0);
    }
    return operation_success(get_null_object());
}

static operation_result_t request_gc(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    assert(!count && thread->program_worker && process->gc_session);
    if (manual_gc)
        assert(gc_session_request(process->gc_session));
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
    assert(atomic_load(&closes[1]) == 1 && atomic_load(&disposals[1]) == 1);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    assert(entered && !permitted);
    permitted = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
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
    const char *mode = strchr(argv[1], '-');
    assert(mode);
    ++mode;
    forced_gc = !strncmp(argv[1], "forced-", 7);
    manual_gc = !strncmp(argv[1], "manual-", 7);
    assert(forced_gc || manual_gc || !strncmp(argv[1], "passive-", 8));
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
    static const builtin_function_t functions[] = {
        {.name = U"resource", .execute = make_resource},
        {.name = U"closeResource", .execute = explicit_close, .min_args = 1},
        {.name = U"checkOpen", .execute = check_open},
        {.name = U"checkClosed", .execute = check_closed},
        {.name = U"awaitCleanup", .execute = await_cleanup},
        {.name = U"permitCleanup", .execute = permit_cleanup},
        {.name = U"requestGC", .execute = request_gc}};
    builtin_function_object_t storage[7] = {0};
    object_static_string_t keys[7] = {0};
    for (size_t i = 0; i < 7; ++i)
        assert(create_object_property(process->main_thread->context->data,
                                      get_static_string_object(&keys[i], functions[i].name),
                                      get_builtin_function_object(&storage[i], &functions[i]),
                                      true)
               == MSTAT_OK);
    const gchar_t *body;
    bool uncaught = !strcmp(mode, "uncaught");
    if (!strcmp(mode, "return"))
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
               U"kept=resource();closeResource(kept);checkClosed();closeResource(kept);kept=null;"
               U"checkClosed();";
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
    string_value_t source =
        format_string(U"var peerResource=func(){var r=resource();};"
                      U"var t=spawn(func(){awaitCleanup();var i=0;while(i<100){var "
                      U"a=[];a.push(a);requestGC();i+=1;}peerResource();permitCleanup();});%s%s",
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
    FREE_STRING(source);
    assert(run(process, code) == (uncaught ? 1 : 0));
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
    free_bytecode(code);
    destroy_process(process);
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
