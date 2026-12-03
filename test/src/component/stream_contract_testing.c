/** @file stream_contract_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Execute the public stream contracts against deterministic native fixtures.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "model/byte_array.h"
#include "model/context.h"
#include "model/stream.h"
#include "model/thread.h"
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>

typedef struct {
    os_mutex_t *model_lock;
    os_mutex_t *gate;
    os_condition_t *changed;
    bool released;
    int status;
    unsigned closes, disposals;
} native_t;

typedef struct {
    stream_object_t stream;
    const gchar_t *name;
    native_t native;
    native_t *unblocks;
    unsigned flushes, writes;
    int64_t position;
} fixture_t;

static int native_close(void *payload) {
    native_t *native = payload;
    assert(!os_mutex_depth(native->model_lock));
    if (native->gate) {
        assert(lock_os_mutex(native->gate) == OS_THREAD_OK);
        while (!native->released)
            assert(wait_os_condition(native->changed, native->gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(native->gate) == OS_THREAD_OK);
    }
    ++native->closes;
    return native->status;
}

static object_t *close_error(process_t *p, int status) {
    assert(status == -17);
    return create_string_object(p, STATIC_STRING(U"close failure"));
}

static void dispose(void *payload) {
    ++((native_t *)payload)->disposals;
}

static operation_result_t perform(object_t *receiver,
                                  stream_operation_t op,
                                  object_t **args,
                                  uint16_t count,
                                  thread_t *thread) {
    fixture_t *fixture = (fixture_t *)receiver;
    if (fixture->native.status)
        return operation_exception(
            create_string_object(thread->process, STATIC_STRING(U"backend failure")));
    switch (op) {
        case STREAM_READ:
            if (fixture->stream.kind == STREAM_KIND_BYTE)
                return create_byte_array_literal(thread, (const uint8_t[]){42}, 1);
            return operation_success(create_string_object(thread->process, STATIC_STRING(U"a")));
        case STREAM_READ_LINE:
            return operation_success(create_string_object(thread->process, STATIC_STRING(U"line")));
        case STREAM_SEEK:
            fixture->position = get_object_integer_value(args[0]).value;
            break;
        case STREAM_TELL:
            return operation_success(create_integer_object(thread->process, fixture->position));
        case STREAM_WRITE:
        case STREAM_WRITE_LINE:
            ++fixture->writes;
            break;
        case STREAM_FLUSH:
            ++fixture->flushes;
            if (fixture->unblocks) {
                native_t *waiting = fixture->unblocks;
                assert(lock_os_mutex(waiting->gate) == OS_THREAD_OK);
                waiting->released = true;
                assert(broadcast_os_condition(waiting->changed) == OS_THREAD_OK);
                assert(unlock_os_mutex(waiting->gate) == OS_THREAD_OK);
            }
            break;
    }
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
    size_t before = get_allocated_memory_size();
    process_t *p = create_process();
    fixture_t fixtures[] = {
        {.name = U"reader", .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_READABLE}},
        {.name = U"writer",
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_WRITABLE | STREAM_SEEKABLE}},
        {.name = U"text",
         .stream = {.kind = STREAM_KIND_TEXT, .capabilities = STREAM_READABLE | STREAM_WRITABLE}},
        {.name = U"faulty",
         .native.status = -17,
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_READABLE | STREAM_WRITABLE | STREAM_SEEKABLE}},
        {.name = U"waiting", .stream.kind = STREAM_KIND_BASE}};
    native_t *waiting = &fixtures[4].native;
    fixtures[1].unblocks = waiting;
    assert(create_os_mutex(&waiting->gate) == OS_THREAD_OK);
    assert(create_os_condition(&waiting->changed) == OS_THREAD_OK);
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(*fixtures); ++i) {
        fixture_t *fixture = &fixtures[i];
        fixture->stream.base = (object_t){.vtbl = get_byte_stream_proto()->vtbl, .process = p};
        fixture->stream.perform = perform;
        fixture->stream.close_error = close_error;
        fixture->native.model_lock = p->execution_mutex;
        fixture->stream.control = create_resource_control(&fixture->native, native_close, dispose);
        assert(fixture->stream.control);
        object_t *key =
            create_string_object(p, (string_value_t){fixture->name, STRLEN(fixture->name), false});
        assert(
            create_object_property(p->main_thread->context->data, key, &fixture->stream.base, true)
            == MSTAT_OK);
        DECREF(key);
    }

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
    process_execution_enter(p);
    assert(configure_gc_boundaries(p, true, true));
    process_execution_leave(p);
    assert(run(p, code) == 0);
    free_bytecode(code);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    destroy_arena(arena);
    FREE_STRING(source);
    assert(!fixtures[0].flushes && !fixtures[0].writes);
    assert(fixtures[1].writes == 1 && fixtures[1].flushes == 1);
    assert(fixtures[2].writes == 3 && fixtures[2].flushes == 1);
    destroy_process(p);
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(*fixtures); ++i) {
        assert(fixtures[i].native.closes == 1);
        release_resource_control(fixtures[i].stream.control, NULL);
        assert(fixtures[i].native.disposals == 1);
    }
    assert(destroy_os_condition(waiting->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(waiting->gate) == OS_THREAD_OK);
    assert(before == get_allocated_memory_size());
    return 0;
}
