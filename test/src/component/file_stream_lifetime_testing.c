/** @file file_stream_lifetime_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Observe real OS file closes across VM cleanup boundaries.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/files/file_backend.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "model/builtin_function.h"
#include "model/context.h"
#include "model/resource_release.h"
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/gc_stats.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdatomic.h>

static atomic_uint closes;
static atomic_bool fail_next, delay_next, waiting;
static os_mutex_t *gate;
static os_condition_t *changed;
static bool permitted;
static gc_stats_t stats;
static uint64_t before_collection;

bool observed_file_close(file_backend_t **owner, fs_error_t *error) {
    assert(owner && *owner);
    if (atomic_exchange(&delay_next, false)) {
        assert(lock_os_mutex(gate) == OS_THREAD_OK);
        atomic_store(&waiting, true);
        while (!permitted)
            assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    }
    assert(close_file_backend(owner, error) && !*owner);
    atomic_fetch_add(&closes, 1);
    if (atomic_exchange(&fail_next, false)) {
        error->native_code = 17;
        error->status = FS_IO;
        return false;
    }
    return true;
}

static operation_result_t close_count(object_t **args, uint16_t count, thread_t *thread) {
    return operation_success(create_integer_object(thread->process, atomic_load(&closes)));
}

static operation_result_t fail_close(object_t **args, uint16_t count, thread_t *thread) {
    atomic_store(&fail_next, true);
    return operation_success(get_null_object());
}

static operation_result_t delay_close(object_t **args, uint16_t count, thread_t *thread) {
    atomic_store(&delay_next, true);
    return operation_success(get_null_object());
}

static operation_result_t close_waiting(object_t **args, uint16_t count, thread_t *thread) {
    return operation_success(get_boolean_object(atomic_load(&waiting)));
}

static operation_result_t request_collection(object_t **args, uint16_t count, thread_t *thread) {
    before_collection = stats.explicit_collections;
    assert(gc_session_request(thread->process->gc_session));
    return operation_success(get_null_object());
}

static operation_result_t resume_close(object_t **args, uint16_t count, thread_t *thread) {
    assert(stats.explicit_collections > before_collection);
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    permitted = true;
    assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
    return operation_success(get_null_object());
}

static void generate_functions(node_t *node, code_builder_t *builder, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, builder, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        generate_functions(get_node_child(node, i), builder, data);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t baseline = get_allocated_memory_size();
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&changed) == OS_THREAD_OK);
    process_t *p = create_process();
    process_execution_enter(p);
    assert(configure_resource_cleanup(p, true, true));
    assert(configure_gc_statistics(p, &stats));
    process_execution_leave(p);
    static const builtin_function_t functions[] = {
        {.name = U"closes", .execute = close_count},
        {.name = U"failNextClose", .execute = fail_close},
        {.name = U"delayNextClose", .execute = delay_close},
        {.name = U"closeWaiting", .execute = close_waiting},
        {.name = U"requestCollection", .execute = request_collection},
        {.name = U"resumeClose", .execute = resume_close}};

    enum {
        N = sizeof(functions) / sizeof(*functions)
    };

    builtin_function_object_t storage[N] = {0};
    object_static_string_t keys[N] = {0};
    for (size_t i = 0; i < N; ++i)
        assert(create_object_property(p->main_thread->context->data,
                                      get_static_string_object(&keys[i], functions[i].name),
                                      get_builtin_function_object(&storage[i], &functions[i]),
                                      true)
               == MSTAT_OK);

    string_value_t source = read_utf8_file(argv[1]);
    assert(source.data);
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *node = parse_analysis_test_program(&memory, source);
    assert(node);
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    generate_bytecode_from_node(node, builder, data);
    generate_functions(node, builder, data);
    bytecode_t *code = link_code_and_data(builder, data);
    assert(run(p, code) == 0);
    assert(atomic_load(&closes) == 13);
    destroy_process(p);
    assert(atomic_load(&closes) == 14);
    free_bytecode(code);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    destroy_arena(arena);
    FREE_STRING(source);
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    assert(remove("lifetime.bin") == 0);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
