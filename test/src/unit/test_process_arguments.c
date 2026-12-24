/** @file test_process_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Identity, GC, rollback and model-lock consistency of argument copying.
 */
#include "test_process_arguments.h"

#include "lib/threads/os_thread.h"
#include "model/array.h"
#include "model/byte_array.h"
#include "model/thread.h"
#include "test_macro.h"
#include "vm/process_arguments.h"

#include <stdio.h>
#include <stdlib.h>

static bool put(object_t *array, size_t index, int64_t value) {
    object_t *key = create_integer_object(array->process, (int64_t)index);
    object_t *number = create_integer_object(array->process, value);
    operation_result_t result =
        array->vtbl->set_index(array->process, array, (object_array_t){&key, 1}, number);
    DECREF(key);
    DECREF(number);
    DECREF(result.value);
    return !result.is_exception;
}

static bool append(object_t *array, object_t *value) {
    operation_result_t result =
        insert_array_elements(array, get_array_elements(array).size, &value, 1);
    DECREF(result.value);
    return !result.is_exception;
}

static int64_t integer_at(object_t *array, size_t index) {
    return get_object_integer_value(get_array_elements(array).items[index]).value;
}

static object_t *array_of(process_t *process, object_t *item) {
    return create_array_object(process, (object_array_t){&item, 1});
}

static bool collect_checkpoint(void *context) {
    collect_garbage(context);
    return true;
}

static bool reject_checkpoint(void *context) {
    size_t *count = context;
    return ++*count < 3;
}

typedef struct {
    process_t *parent, *child;
    object_t *chain;
    process_arguments_t *arguments;
    process_arguments_status_t status;
} deep_copy_t;

static void *deep_copy(void *context) {
    deep_copy_t *task = context;
    process_execution_enter(task->parent);
    task->status = copy_process_arguments(task->parent,
                                          task->child,
                                          (object_array_t){&task->chain, 1},
                                          NULL,
                                          NULL,
                                          task->arguments);
    process_execution_leave(task->parent);
    return NULL;
}

bool test_process_argument_graph() {
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child);
    process_execution_enter(parent);
    size_t roots = child->gc_roots_size;
    process_arguments_t arguments = {0};
    ASSERT(copy_process_arguments(parent, child, (object_array_t){0}, NULL, NULL, &arguments)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(arguments.root.serial && !process_argument_values(&arguments).size);
    release_process_arguments(&arguments);
    ASSERT(child->gc_roots_size == roots);

    object_t *values[] = {get_null_object(),
                          get_boolean_object(true),
                          create_integer_object(parent, INT64_MAX),
                          create_real_number_object(parent, 3.5),
                          create_character_object(parent, 0x1f642),
                          create_string_object(parent, STATIC_STRING(U"some string"))};
    uint8_t data[] = {1, 0, 255};
    operation_result_t bytes = create_byte_array_literal(parent->main_thread, data, sizeof(data));
    ASSERT(!bytes.is_exception);
    object_t *array = array_of(parent, values[2]);
    ASSERT(append(array, array));
    ASSERT(append(array, bytes.value));
    object_t *read_only = create_read_only_array_object(parent, (object_array_t){&array, 1});
    object_t *input[] = {array,
                         array,
                         read_only,
                         bytes.value,
                         values[0],
                         values[1],
                         values[2],
                         values[3],
                         values[4],
                         values[5],
                         values[5]};
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){input, 11},
                                  collect_checkpoint,
                                  child,
                                  &arguments)
           == PROCESS_ARGUMENTS_OK);
    object_array_t copied = process_argument_values(&arguments);
    ASSERT(copied.size == 11 && copied.items[0] == copied.items[1] && copied.items[0] != array);
    ASSERT(get_array_elements(copied.items[0]).items[1] == copied.items[0]);
    ASSERT(get_array_elements(copied.items[0]).items[2] == copied.items[3]);
    ASSERT(is_read_only_array(copied.items[2])
           && get_array_elements(copied.items[2]).items[0] == copied.items[0]);
    ASSERT(copied.items[4] == get_null_object() && copied.items[5] == get_boolean_object(true));
    ASSERT(get_object_integer_value(copied.items[6]).value == INT64_MAX);
    ASSERT(get_object_real_value(copied.items[7]).value == 3.5);
    ASSERT(is_character_object(copied.items[8])
           && compare_objects_using_vtbl(copied.items[8], values[4]) == 0);
    ASSERT(copied.items[9] == copied.items[10] && copied.items[9]->process == child
           && compare_objects_using_vtbl(copied.items[9], values[5]) == 0);
    byte_buffer_t *buffer = get_byte_array_storage(copied.items[3]);
    ASSERT(buffer && buffer->length == 3 && buffer->data[0] == 1 && !buffer->data[1]
           && buffer->data[2] == 255);
    ASSERT(buffer != get_byte_array_storage(bytes.value));
    ASSERT(put(copied.items[0], 0, 42) && integer_at(array, 0) == INT64_MAX);
    release_process_arguments(&arguments);
    collect_garbage(child);
    ASSERT(child->gc_roots_size == roots);
    /* An extended ByteArray needs the future object/field transfer stage; do not
     * turn it silently into a plain payload. An empty ordinary buffer is valid. */
    operation_result_t empty = create_byte_array_literal(parent->main_thread, NULL, 0);
    ASSERT(!empty.is_exception);
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){&empty.value, 1},
                                  NULL,
                                  NULL,
                                  &arguments)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(!get_byte_array_storage(process_argument_values(&arguments).items[0])->length);
    release_process_arguments(&arguments);
    object_t *extra = create_string_object(parent, STATIC_STRING(U"extra"));
    ASSERT(create_object_property(empty.value, extra, get_null_object(), false) == MSTAT_OK);
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){&empty.value, 1},
                                  NULL,
                                  NULL,
                                  &arguments)
           == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!arguments.root.serial && child->gc_roots_size == roots);
    DECREF(extra);
    DECREF(empty.value);
    for (size_t i = 0; i < 6; ++i)
        DECREF(values[i]);
    DECREF(read_only);
    DECREF(bytes.value);
    DECREF(array);

    /* A cycle is wired before discovering the unsupported descendant. This
     * needs tracing rollback, not just releasing the temporary roots. */
    collect_garbage(child);
    size_t objects = child->objects.size;
    object_t *bad = get_root_object();
    object_t *nested = array_of(parent, bad);
    array = array_of(parent, nested);
    ASSERT(append(array, array));
    ASSERT(
        copy_process_arguments(parent, child, (object_array_t){&array, 1}, NULL, NULL, &arguments)
        == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!arguments.root.serial && child->gc_roots_size == roots
           && child->objects.size == objects);
    DECREF(nested);
    DECREF(array);
    object_t *chain = get_null_object();
    INCREF(chain);
    for (size_t i = 0; i < 30000; ++i) {
        object_t *next = array_of(parent, chain);
        DECREF(chain);
        chain = next;
    }
    size_t checkpoints = 0;
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){&chain, 1},
                                  reject_checkpoint,
                                  &checkpoints,
                                  &arguments)
           == PROCESS_ARGUMENTS_CANCELLED);
    ASSERT(checkpoints == 3 && child->gc_roots_size == roots && child->objects.size == objects);
    /* A deliberately small C stack makes recursion fail far before 30,000 edges. */
    deep_copy_t task = {.parent = parent, .child = child, .chain = chain, .arguments = &arguments};
    os_thread_t *deep;
    process_execution_leave(parent);
    ASSERT(create_os_thread(&deep, deep_copy, &task, 256 * 1024) == OS_THREAD_OK);
    ASSERT(join_os_thread(deep, NULL) == OS_THREAD_OK && task.status == PROCESS_ARGUMENTS_OK);
    ASSERT(destroy_os_thread(deep) == OS_THREAD_OK);
    process_execution_enter(parent);
    object_t *leaf = process_argument_values(&arguments).items[0];
    for (size_t i = 0; i < 30000; ++i) {
        ASSERT(leaf->process == child && leaf->vtbl->type == TYPE_ARRAY);
        leaf = get_array_elements(leaf).items[0];
    }
    ASSERT(leaf == get_null_object());
    DECREF(chain);
    process_execution_leave(parent);
    destroy_process(parent);
    collect_garbage(child);
    ASSERT(child->gc_roots_size == roots + 1);
    release_process_arguments(&arguments);
    collect_garbage(child);
    ASSERT(child->gc_roots_size == roots && child->objects.size == objects);
    destroy_process(child);
    return true;
}

typedef struct {
    process_t *parent;
    object_t *array, *nested, *bytes;
    os_mutex_t *mutex;
    os_condition_t *condition;
    bool attempting, done, success;
} writer_t;

static void *writer(void *context) {
    writer_t *state = context;
    if (lock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    state->attempting = true;
    if (broadcast_os_condition(state->condition) != OS_THREAD_OK
        || unlock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    process_execution_enter(state->parent);
    uint8_t raw[] = {2, 0};
    byte_buffer_t bytes = {.data = raw, .length = sizeof(raw), .capacity = sizeof(raw)};
    state->success = put(state->array, 0, 2) && put(state->nested, 0, 2)
                     && write_byte_array_bytes(state->bytes, 0, &bytes);
    process_execution_leave(state->parent);
    if (lock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    state->done = true;
    if (broadcast_os_condition(state->condition) != OS_THREAD_OK
        || unlock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    return NULL;
}

static bool still_blocked(void *context) {
    writer_t *state = context;
    if (lock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    bool blocked = state->attempting && !state->done;
    if (unlock_os_mutex(state->mutex) != OS_THREAD_OK)
        abort();
    return blocked;
}

bool test_process_argument_snapshot_race() {
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child);
    process_execution_enter(parent);
    object_t *one = get_static_integer_object(1);
    object_t *array = array_of(parent, one), *nested = array_of(parent, one);
    uint8_t initial[] = {1, 0};
    operation_result_t bytes =
        create_byte_array_literal(parent->main_thread, initial, sizeof(initial));
    ASSERT(!bytes.is_exception && append(array, nested) && append(nested, bytes.value));
    writer_t state = {.parent = parent, .array = array, .nested = nested, .bytes = bytes.value};
    ASSERT(create_os_mutex(&state.mutex) == OS_THREAD_OK);
    ASSERT(create_os_condition(&state.condition) == OS_THREAD_OK);
    os_thread_t *thread;
    ASSERT(create_os_thread(&thread, writer, &state, 0) == OS_THREAD_OK);
    ASSERT(lock_os_mutex(state.mutex) == OS_THREAD_OK);
    while (!state.attempting)
        ASSERT(wait_os_condition(state.condition, state.mutex) == OS_THREAD_OK);
    ASSERT(unlock_os_mutex(state.mutex) == OS_THREAD_OK);
    object_t *input[] = {array, nested, bytes.value};
    process_arguments_t snapshot = {0};
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){input, 3},
                                  still_blocked,
                                  &state,
                                  &snapshot)
           == PROCESS_ARGUMENTS_OK);
    process_execution_leave(parent);
    ASSERT(join_os_thread(thread, NULL) == OS_THREAD_OK && state.success && state.done);
    ASSERT(destroy_os_thread(thread) == OS_THREAD_OK);
    ASSERT(destroy_os_condition(state.condition) == OS_THREAD_OK);
    ASSERT(destroy_os_mutex(state.mutex) == OS_THREAD_OK);
    object_array_t copied = process_argument_values(&snapshot);
    ASSERT(integer_at(array, 0) == 2 && integer_at(nested, 0) == 2);
    ASSERT(get_byte_array_storage(bytes.value)->data[0] == 2);
    ASSERT(integer_at(copied.items[0], 0) == 1 && integer_at(copied.items[1], 0) == 1);
    ASSERT(get_array_elements(copied.items[0]).items[1] == copied.items[1]);
    ASSERT(get_array_elements(copied.items[1]).items[1] == copied.items[2]);
    ASSERT(get_byte_array_storage(copied.items[2])->data[0] == 1);
    /* A second snapshot after the writer's commit observes its complete state. */
    process_arguments_t after = {0};
    process_execution_enter(parent);
    ASSERT(copy_process_arguments(parent, child, (object_array_t){input, 3}, NULL, NULL, &after)
           == PROCESS_ARGUMENTS_OK);
    process_execution_leave(parent);
    object_array_t next = process_argument_values(&after);
    ASSERT(integer_at(next.items[0], 0) == 2 && integer_at(next.items[1], 0) == 2
           && get_byte_array_storage(next.items[2])->data[0] == 2);
    release_process_arguments(&after);
    ASSERT(put(copied.items[1], 0, 42) && integer_at(nested, 0) == 2);
    uint8_t raw[] = {7};
    byte_buffer_t replacement = {.data = raw, .length = 1, .capacity = 1};
    ASSERT(write_byte_array_bytes(copied.items[2], 0, &replacement));
    ASSERT(get_byte_array_storage(bytes.value)->data[0] == 2);
    DECREF(array);
    DECREF(nested);
    DECREF(bytes.value);
    destroy_process(parent);
    ASSERT(get_byte_array_storage(copied.items[2])->data[0] == 7);
    release_process_arguments(&snapshot);
    destroy_process(child);
    return true;
}
