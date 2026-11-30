/** @file resource_finalization_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Characterizes blocking destruction; does not implement resource finalization.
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
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>
#include <string.h>

static process_t *process;
static os_mutex_t *gate;
static os_condition_t *changed;
static bool entered, permitted, shutdown_mode;
static unsigned closes;
static object_vtbl_t original, instrumented;

/* No timers: a foreign host thread probes while the destructor is parked. */
static void *observer(void *unused) {
    (void)unused;
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    while (!entered)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    if (shutdown_mode) {
        assert(try_lock_os_mutex(process->execution_mutex) == OS_THREAD_OK);
        assert(unlock_os_mutex(process->execution_mutex) == OS_THREAD_OK);
    } else {
        assert(try_lock_os_mutex(process->execution_mutex) == OS_THREAD_BUSY);
    }
    permitted = true;
    assert(signal_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return NULL;
}

static void blocking_close(void) {
    assert(process->draining_releases || process->gc_collecting || process->destroying);
    assert(shutdown_mode || os_mutex_depth(process->execution_mutex) > 0);
    /* Existing builtin wait publication is unavailable in a destructor. */
    if (process->main_thread)
        assert(!gc_call_wait_begin(process->main_thread));
    else
        assert(shutdown_mode && !process->gc_session);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    assert(!entered && !closes);
    entered = true;
    assert(signal_os_condition(changed) == OS_THREAD_OK);
    while (!permitted)
        assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    ++closes;
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
}

static void finalize(object_t *obj) {
    blocking_close();
    original.finalize_last_ref(obj);
}

static bool sweep(object_t *obj) {
    if (((array_object_t *)obj)->state == UNMARKED)
        blocking_close();
    return original.sweep(obj);
}

static void release(object_t *obj) {
    blocking_close();
    original.release(obj);
}

static object_t *resource(void) {
    object_t *obj = create_array_object(process, (object_array_t){0});
    original = *obj->vtbl;
    instrumented = original;
    instrumented.finalize_last_ref = finalize;
    instrumented.sweep = sweep;
    instrumented.release = release;
    obj->vtbl = &instrumented;
    return obj;
}

static operation_result_t make_resource(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count);
    return operation_success(resource());
}

static operation_result_t check_closed(object_t **args, uint16_t count, thread_t *thread) {
    (void)args;
    (void)thread;
    assert(!count && closes == 1);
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
    shutdown_mode = !strcmp(argv[1], "shutdown");
    size_t baseline = get_allocated_memory_size();
    process = create_process();
    assert(process);
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&changed) == OS_THREAD_OK);
    os_thread_t *peer;
    assert(create_os_thread(&peer, observer, NULL, 0) == OS_THREAD_OK);
    if (!strcmp(argv[1], "return") || !strcmp(argv[1], "exception")) {
        static const builtin_function_t functions[] = {
            {.name = U"resource", .execute = make_resource},
            {.name = U"checkClosed", .execute = check_closed}};
        builtin_function_object_t storage[2] = {0};
        object_static_string_t keys[2] = {0};
        for (size_t i = 0; i < 2; ++i)
            assert(create_object_property(process->main_thread->context->data,
                                          get_static_string_object(&keys[i], functions[i].name),
                                          get_builtin_function_object(&storage[i], &functions[i]),
                                          true)
                   == MSTAT_OK);
        const gchar_t *source =
            !strcmp(argv[1], "return")
                ? U"var f=func(){var r=resource();};f();checkClosed();"
                : U"var f=func(){var r=resource();throw \"original\";};"
                  U"var caught=false;try{f();}catch(e){if(e!=\"original\")throw 1;"
                  U"caught=true;checkClosed();}if(!caught)throw 2;";
        arena_t *arena = create_arena(16);
        parser_memory_t memory = {arena, arena, arena, arena};
        size_t length = 0;
        while (source[length])
            ++length;
        node_t *node =
            parse_analysis_test_program(&memory, (string_value_t){source, length, false});
        assert(node);
        code_builder_t *builder = create_code_builder();
        data_builder_t *data = create_data_builder();
        generate_bytecode_from_node(node, builder, data);
        deferred(node, builder, data);
        bytecode_t *code = link_code_and_data(builder, data);
        destroy_code_builder(builder);
        destroy_data_builder(data);
        destroy_arena(arena);
        assert(run(process, code) == 0);
        free_bytecode(code);
        destroy_process(process);
    } else {
        process_execution_enter(process);
        object_t *obj = resource();
        if (!strcmp(argv[1], "cycle")) {
            operation_result_t result = insert_array_elements(obj, 0, &obj, 1);
            assert(!result.is_exception);
            DECREF(result.value);
            DECREF(obj);
            collect_garbage(process);
        } else if (!strcmp(argv[1], "decref")) {
            DECREF(obj);
        } else {
            assert(!strcmp(argv[1], "shutdown"));
            /* Retained object reaches the shutdown release path, not last DECREF. */
        }
        process_execution_leave(process);
        destroy_process(process);
    }
    assert(join_os_thread(peer, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(peer) == OS_THREAD_OK);
    assert(closes == 1);
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
