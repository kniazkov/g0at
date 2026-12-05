/** @file byte_array_concurrency_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Concurrent model operations and owned snapshots use the same process mutex.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/memory/allocate.h"
#include "model/builtin_function.h"
#include "model/byte_array.h"
#include "model/context.h"
#include "model/thread.h"
#include "unit/analysis_test_support.h"
#include "vm/gc.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>
#include <string.h>

static process_t *process;
static object_t *arrays[2];
static os_mutex_t *gate;
static os_condition_t *changed;
static unsigned arrived, generation;
static const unsigned rounds = 1000;

static enum {
    FILL,
    RESIZE,
    PAIR,
    SELF
} mode;

/* Every round starts with three live OS threads attempting the same shared lock.
   Never wait on this barrier while holding model protection. */
static void rendezvous(void) {
    assert(lock_os_mutex(gate) == OS_THREAD_OK);
    unsigned previous = generation;
    if (++arrived == 3) {
        arrived = 0;
        ++generation;
        assert(broadcast_os_condition(changed) == OS_THREAD_OK);
    } else {
        while (generation == previous)
            assert(wait_os_condition(changed, gate) == OS_THREAD_OK);
    }
    assert(unlock_os_mutex(gate) == OS_THREAD_OK);
}

static operation_result_t
call(object_t *receiver, const gchar_t *name, object_t **args, uint16_t count) {
    object_t *key = create_string_object(process, (string_value_t){name, STRLEN(name), false});
    object_t *owner = receiver == get_string_proto() ? receiver : get_byte_array_proto();
    const builtin_function_t *method =
        ((builtin_function_object_t *)get_object_property(owner, key))->descriptor;
    DECREF(key);
    return method->execute_method(receiver, args, count, process->main_thread);
}

static void consume(operation_result_t result) {
    assert(!result.is_exception);
    DECREF(result.value);
}

static void resize_to(object_t *array, size_t size) {
    object_t *args[] = {create_integer_object(process, (int64_t)size),
                        get_static_integer_object(65)};
    consume(call(array, U"resize", args, 2));
    DECREF(args[0]);
}

static void uniform(const byte_buffer_t *copy) {
    if (!copy->length)
        return;
    uint8_t byte = copy->data[0];
    assert(byte == 65 || (mode == FILL && byte == 66));
    for (size_t i = 0; i < copy->length; ++i)
        assert(copy->data[i] == byte);
}

static void *writer(void *argument) {
    size_t id = *(size_t *)argument;
    for (unsigned i = 0; i < rounds; ++i) {
        rendezvous();
        process_execution_enter(process);
        object_t *a = arrays[mode == PAIR ? id : 0];
        if (mode == FILL) {
            object_t *byte = get_static_integer_object(65 + (int64_t)id);
            consume(call(a, U"fill", &byte, 1));
        } else if (mode == RESIZE) {
            /* Include empty storage, geometric growth, realloc and shrink. */
            if (i % 3 == 0)
                consume(call(a, U"clear", NULL, 0));
            else
                resize_to(a, i % 3 == 1 ? 8192 : 17);
            consume(call(a, U"shrinkToFit", NULL, 0));
        } else if (mode == PAIR) {
            object_t *b = arrays[1 - id];
            object_t *args[] = {b,
                                get_integer_zero(),
                                get_integer_zero(),
                                get_static_integer_object(16)};
            consume(call(a, U"copyTo", args, 4));
            object_t *append_args[] = {b, get_integer_zero(), get_static_integer_object(16)};
            consume(call(a, U"append", append_args, 3));
            resize_to(a, 32);
        } else {
            if (get_byte_array_storage(a)->length >= 128)
                resize_to(a, 16);
            consume(call(a, U"shrinkToFit", NULL, 0));
            consume(call(a, U"append", &a, 1));
            object_t *args[] = {a,
                                get_integer_zero(),
                                get_static_integer_object(1),
                                get_static_integer_object(15)};
            consume(call(a, U"copyTo", args, 4));
        }
        /* Indexed mutation and public length must agree with actual storage. */
        byte_buffer_t *buffer = get_byte_array_storage(a);
        assert(get_object_integer_value(get_object_property(a, get_string_length())).value
               == (int64_t)buffer->length);
        if (buffer->length) {
            object_t *index = get_integer_zero();
            object_t *byte = get_static_integer_object(buffer->data[0]);
            consume(byte_array_set_index(process, a, (object_array_t){&index, 1}, byte));
            consume(byte_array_get_index(process, a, (object_array_t){&index, 1}));
        }
        process_execution_leave(process);
    }
    return NULL;
}

static void *reader(void *unused) {
    (void)unused;
    for (unsigned i = 0; i < rounds; ++i) {
        rendezvous();
        byte_buffer_t copy = {0};
        size_t offset = mode == RESIZE ? 16 : 0;
        size_t length = 16;
        bool ok = snapshot_byte_array_range(arrays[0], offset, i % 2 ? &length : NULL, &copy);
        if (ok) {
            if (mode == RESIZE)
                assert(copy.length == (i % 2 ? 16 : 1)
                       || (!(i % 2) && (copy.length == 16 || copy.length == 8176)));
            uniform(&copy);
        } else {
            assert(mode == RESIZE);
            assert(!copy.data && !copy.length && !copy.capacity);
        }
        /* The snapshot is inspected and freed outside all model protection. */
        byte_buffer_destroy(&copy);
        process_execution_enter(process);
        object_t *a = arrays[0];
        string_value_t text = byte_array_snapshot(a);
        assert(text.length == 1 + 2 * get_byte_array_storage(a)->length);
        FREE_STRING(text);
        object_t *zero = get_integer_zero();
        consume(call(a, U"slice", &zero, 1));
        object_t *byte = get_static_integer_object(65);
        consume(call(a, U"indexOf", &byte, 1));
        consume(call(get_string_proto(), U"fromUtf8", &a, 1));
        object_t *clone = clone_object(process, a);
        object_t *flat =
            flat_object_with_access(process, a, &process->main_thread->context->access);
        operation_result_t equal = a->vtbl->equal(process, a, clone);
        assert(!equal.is_exception && get_object_boolean_value(equal.value));
        consume(equal);
        assert(get_object_boolean_value(a) == (get_byte_array_storage(a)->length != 0));
        DECREF(clone);
        DECREF(flat);
        /* Both arrays stay rooted while a real collection runs between mutations. */
        collect_garbage(process);
        process_execution_leave(process);
    }
    return NULL;
}

static void snapshot_contract(void) {
    byte_buffer_t copy = {0};
    size_t length = 0;
    assert(snapshot_byte_array_range(arrays[0], 32, NULL, &copy) && !copy.length);
    assert(snapshot_byte_array_range(arrays[0], 32, &length, &copy) && !copy.length);
    length = 1;
    assert(!snapshot_byte_array_range(arrays[0], 32, &length, &copy));
    length = SIZE_MAX;
    assert(!snapshot_byte_array_range(arrays[0], 0, &length, &copy));
    assert(!snapshot_byte_array_range(arrays[0], SIZE_MAX, NULL, &copy));
    assert(!snapshot_byte_array_range(get_byte_array_proto(), 0, NULL, &copy));
    assert(!snapshot_byte_array_range(NULL, 0, NULL, &copy));
    assert(!snapshot_byte_array_range(arrays[0], 0, NULL, NULL));
    assert(!copy.data && !copy.length && !copy.capacity);
    process_execution_enter(process);
    process_execution_enter(process);
    assert(snapshot_byte_array_range(arrays[0], 0, NULL, &copy));
    assert(os_mutex_depth(process->execution_mutex) == 2);
    assert(!snapshot_byte_array_range(arrays[0], 0, NULL, &copy));
    assert(copy.length == 32 && copy.data[0] == 65);
    assert(!snapshot_byte_array_range(arrays[0], 0, NULL, get_byte_array_storage(arrays[0])));
    resize_to(arrays[0], 8192);
    consume(call(arrays[0], U"clear", NULL, 0));
    consume(call(arrays[0], U"shrinkToFit", NULL, 0));
    resize_to(arrays[0], 32);
    process_execution_leave(process);
    process_execution_leave(process);
    uniform(&copy);
    byte_buffer_destroy(&copy);
}

static void deferred(node_t *node, code_builder_t *builder, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, builder, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        deferred(get_node_child(node, i), builder, data);
}

/* Public dispatch, real Goat workers and collection at every supported boundary. */
static void vm_workers(void) {
    size_t baseline = get_allocated_memory_size();
    process_t *p = create_process();
    /* Exercise every root getter through the production indirect-call table. */
    string_value_t source =
        STATIC_STRING(U"var roots=[Array,Boolean,ByteArray,Character,Function,Integer,Null,Number,"
                      U"Object,Real,String,StringBuilder,Exceptions,pi];"
                      U"var a=#41414141414141414141414141414141;var b=a.clone();"
                      U"var work=func(x,y){var i=0;while(i<100){"
                      U"x.resize(32,65);x.fill(65);x[0]=65;"
                      U"x.copyTo(y,0,0,16);x.append(y,0,16);x.shrinkToFit();"
                      U"x.copyTo(x,0,1,15);x.append(x);x.resize(16);i+=1;}};"
                      U"var t=spawn(work,a,b);var u=spawn(work,b,a);var i=0;"
                      U"while(i<100){var s=a.slice(0);var c=s.clone();var f=s.flat();"
                      U"if(s!=c||s!=f||!s)throw 1;var j=0;"
                      U"while(j<s.length){if(s[j]!=65)throw 2;j+=1;}"
                      U"if(s.indexOf(65)!=0)throw 3;"
                      U"if(String.fromUtf8(s).length!=s.length)throw 4;"
                      U"if(str(s).length!=s.length*2+1)throw 5;i+=1;}join(t);join(u);");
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
    process_execution_enter(p);
    assert(configure_gc_boundaries(p, true, true));
    process_execution_leave(p);
    assert(run(p, code) == 0);
    free_bytecode(code);
    destroy_process(p);
    assert(get_allocated_memory_size() == baseline);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "vm")) {
        vm_workers();
        return 0;
    }
    if (!strcmp(argv[1], "fill"))
        mode = FILL;
    else if (!strcmp(argv[1], "resize"))
        mode = RESIZE;
    else if (!strcmp(argv[1], "pair"))
        mode = PAIR;
    else {
        assert(!strcmp(argv[1], "self"));
        mode = SELF;
    }
    size_t baseline = get_allocated_memory_size();
    process = create_process();
    object_t *proto = get_byte_array_proto();
    gc_root_handle_t roots[2];
    for (size_t i = 0; i < 2; ++i) {
        arrays[i] = create_user_defined_object(process, (object_array_t){&proto, 1});
        consume(initialize_byte_array(arrays[i]));
        resize_to(arrays[i], 32);
        roots[i] = register_gc_root(process, arrays[i]);
        assert(roots[i].serial);
    }
    snapshot_contract();
    if (mode == FILL)
        resize_to(arrays[0], 65536);
    assert(create_os_mutex(&gate) == OS_THREAD_OK);
    assert(create_os_condition(&changed) == OS_THREAD_OK);
    os_thread_t *workers[3];
    size_t ids[] = {0, 1};
    assert(create_os_thread(&workers[0], writer, &ids[0], 0) == OS_THREAD_OK);
    assert(create_os_thread(&workers[1], writer, &ids[1], 0) == OS_THREAD_OK);
    assert(create_os_thread(&workers[2], reader, NULL, 0) == OS_THREAD_OK);
    for (size_t i = 0; i < 3; ++i) {
        assert(join_os_thread(workers[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(workers[i]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate) == OS_THREAD_OK);
    byte_buffer_t detached = {0};
    assert(snapshot_byte_array_range(arrays[1], 0, NULL, &detached));
    for (size_t i = 0; i < 2; ++i) {
        assert(unregister_gc_root(process, roots[i]));
        DECREF(arrays[i]);
    }
    destroy_process(process);
    uniform(&detached);
    byte_buffer_destroy(&detached);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
