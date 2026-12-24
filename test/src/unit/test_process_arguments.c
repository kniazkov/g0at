/** @file test_process_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Identity, GC, rollback and model-lock consistency of argument copying.
 */
#include "test_process_arguments.h"

#include "lib/threads/os_thread.h"
#include "model/array.h"
#include "model/byte_array.h"
#include "model/thread.h"
#include "model/transfer.h"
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
    /* The object/field stage preserves extended ByteArray data, not only its payload. */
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
           == PROCESS_ARGUMENTS_OK);
    object_t *extended = process_argument_values(&arguments).items[0];
    ASSERT(!get_byte_array_storage(extended)->length && get_object_field_count(extended) == 2);
    object_t *child_key = create_string_object(child, STATIC_STRING(U"extra"));
    ASSERT(get_object_property(extended, child_key) == get_null_object());
    DECREF(child_key);
    release_process_arguments(&arguments);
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
    object_t *bad = &parent->current_process.base;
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

static object_t *storage(process_t *process, object_t **parents, size_t count) {
    return create_user_defined_object_in_file(process,
                                              (object_array_t){parents, count},
                                              process->module,
                                              3);
}

bool test_copied_user_storage() {
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child);
    process_execution_enter(parent);
    object_t *root = get_root_object();
    object_t *base = storage(parent, &root, 1), *left = storage(parent, &base, 1),
             *right = storage(parent, &base, 1);
    object_t *branches[] = {left, right};
    object_t *item = storage(parent, branches, 2);
    ASSERT(base && left && right && item);
    enable_prototype_shadowing(item);
    object_t *key = create_string_object(parent, STATIC_STRING(U"n"));
    object_t *data = create_string_object(parent, STATIC_STRING(U"data"));
    object_t *private_key = create_string_object(parent, STATIC_STRING(U"private"));
    object_t *protected_key = create_string_object(parent, STATIC_STRING(U"protected"));
    object_t *pending_key = create_string_object(parent, STATIC_STRING(U"pending"));
    object_t *one = get_static_integer_object(1), *two = get_static_integer_object(2);
    object_t *array = array_of(parent, item);
    field_cell_t *base_field = create_object_field_in_file(base,
                                                           key,
                                                           one,
                                                           true,
                                                           ACCESS_EXTERNAL,
                                                           parent->module,
                                                           3,
                                                           get_object_access_domain(base),
                                                           true);
    ASSERT(base_field);
    ASSERT(create_object_field_in_file(left,
                                       key,
                                       two,
                                       false,
                                       ACCESS_PUBLIC,
                                       parent->module,
                                       3,
                                       get_object_access_domain(left),
                                       true));
    ASSERT(create_object_field_in_file(base,
                                       data,
                                       array,
                                       false,
                                       ACCESS_FILE,
                                       parent->module,
                                       3,
                                       get_object_access_domain(base),
                                       true));
    ASSERT(create_object_field_in_file(item,
                                       private_key,
                                       item,
                                       true,
                                       ACCESS_PRIVATE,
                                       parent->module,
                                       3,
                                       get_object_access_domain(item),
                                       true));
    ASSERT(create_object_field_in_file(base,
                                       protected_key,
                                       item,
                                       false,
                                       ACCESS_PROTECTED,
                                       parent->module,
                                       3,
                                       get_object_access_domain(base),
                                       true));
    /* Two same-key cells, one hidden, sharing an otherwise detached declaration domain. */
    module_t *other_module = create_module_identity();
    access_domain_t *other_domain = create_access_domain(other_module);
    ASSERT(create_object_field_in_file(item,
                                       key,
                                       two,
                                       true,
                                       ACCESS_PRIVATE,
                                       other_module,
                                       8,
                                       other_domain,
                                       true));
    ASSERT(create_object_field_in_file(item,
                                       key,
                                       one,
                                       false,
                                       ACCESS_PRIVATE,
                                       parent->module,
                                       3,
                                       get_object_access_domain(base),
                                       false));
    ASSERT(create_object_field_in_file(right,
                                       pending_key,
                                       get_null_object(),
                                       false,
                                       ACCESS_FILE,
                                       other_module,
                                       8,
                                       other_domain,
                                       true));
    field_cell_t *pending = get_own_field_cell(right, pending_key);
    pending->pending_initialization = true;
    object_t *view_parents[] = {item, base};
    object_t *view = storage(parent, view_parents, 2);
    set_inheritance_prototype_count(view, 0);
    mark_transfer_view(view);
    object_t *args[] =
        {item, base, left, right, array, view, &parent->builtins, &parent->process_proto.base};
    process_arguments_t arguments = {0};
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){args, 8},
                                  collect_checkpoint,
                                  child,
                                  &arguments)
           == PROCESS_ARGUMENTS_OK);
    object_array_t copies = process_argument_values(&arguments);
    object_t *ci = copies.items[0], *cb = copies.items[1], *cl = copies.items[2],
             *cr = copies.items[3];
    ASSERT(get_inheritance_prototypes(ci).size == 2 && get_inheritance_prototypes(ci).items[0] == cl
           && get_inheritance_prototypes(ci).items[1] == cr);
    ASSERT(get_inheritance_prototypes(cl).items[0] == cb
           && get_inheritance_prototypes(cr).items[0] == cb);
    object_array_t old_order = get_object_topology(item), new_order = get_object_topology(ci);
    ASSERT(old_order.size == new_order.size && object_shadows_inherited(ci));
    ASSERT(get_object_file_id(ci) == 3 && get_object_module(ci) == child->module);
    ASSERT(get_object_field_count(item) == get_object_field_count(ci));
    for (size_t i = 0; i < get_object_field_count(item); ++i) {
        field_cell_t *old = get_object_field_at(item, i), *copied_cell = get_object_field_at(ci, i);
        ASSERT(old != copied_cell && old->domain != copied_cell->domain
               && old->module != copied_cell->module);
        ASSERT(!compare_objects_using_vtbl(old->key, copied_cell->key)
               && old->file_id == copied_cell->file_id && old->modifier == copied_cell->modifier
               && old->is_constant == copied_cell->is_constant);
    }
    object_array_t old_keys = get_object_keys(item), new_keys = get_object_keys(ci);
    ASSERT(old_keys.size == new_keys.size);
    for (size_t i = 0; i < old_keys.size; ++i)
        ASSERT(!compare_objects_using_vtbl(old_keys.items[i], new_keys.items[i]));
    for (size_t i = 0; i < old_order.size; ++i)
        ASSERT(new_order.items[i]
               == (old_order.items[i] == base    ? cb
                   : old_order.items[i] == left  ? cl
                   : old_order.items[i] == right ? cr
                                                 : root));
    ASSERT(get_array_elements(copies.items[4]).items[0] == ci);
    ASSERT(copies.items[6] == &child->builtins && copies.items[7] == &child->process_proto.base);
    ASSERT(get_transfer_view_storage(copies.items[5]) == ci
           && !get_inheritance_prototypes(copies.items[5]).size);
    INCREF(cb);
    push_object_onto_stack(child->main_thread->data_stack, cb);
    ASSERT(call_object(get_function_instance_of(), 1, ci, child->main_thread));
    object_t *is_instance = pop_object_from_stack(child->main_thread->data_stack);
    ASSERT(get_object_boolean_value(is_instance));
    DECREF(is_instance);
    function_access_t original, copied;
    init_function_access_in_file(&original, parent->module, 3);
    init_function_access_in_file(&copied, child->module, 3);
    object_t *ck = create_string_object(child, STATIC_STRING(U"n"));
    object_t *cd = create_string_object(child, STATIC_STRING(U"data"));
    object_t *cp = create_string_object(child, STATIC_STRING(U"private"));
    object_t *cprotected = create_string_object(child, STATIC_STRING(U"protected"));
    object_t *cpend = create_string_object(child, STATIC_STRING(U"pending"));
    ASSERT(lookup_accessible_property(&original, item, key, true).status == MSTAT_ACCESS_DENIED);
    ASSERT(lookup_accessible_property(&copied, ci, ck, true).status == MSTAT_ACCESS_DENIED);
    ASSERT(lookup_accessible_property(&copied, cl, ck, true).value == two);
    ASSERT(lookup_accessible_property(&copied, ci, cd, true).value == copies.items[4]);
    ASSERT(lookup_accessible_property(&copied, ci, cp, true).status == MSTAT_ACCESS_DENIED);
    ASSERT(lookup_accessible_property(&copied, ci, cprotected, true).status == MSTAT_ACCESS_DENIED);
    field_cell_t *private_cell = get_own_field_cell(ci, cp);
    ASSERT(private_cell && private_cell->object == ci
           && private_cell->domain != get_object_access_domain(item));
    ASSERT(private_cell->domain == get_object_access_domain(ci) && private_cell->is_constant);
    add_function_access_domain(&copied, get_object_access_domain(ci));
    add_function_access_domain(&original, get_object_access_domain(item));
    ASSERT(lookup_accessible_property(&copied, ci, cp, true).value == ci);
    ASSERT(lookup_accessible_property(&original, item, private_key, true).value == item);
    add_protected_object_access(&copied, cb);
    add_protected_object_access(&original, base);
    ASSERT(lookup_accessible_property(&copied, ci, cprotected, true).value == ci);
    ASSERT(lookup_accessible_property(&original, item, protected_key, true).value == item);
    add_function_access_domain(&copied, get_object_access_domain(cb));
    add_function_access_domain(&original, get_object_access_domain(base));
    field_cell_t *hidden = get_domain_field_cell(ci, ck, get_object_access_domain(cb));
    ASSERT(hidden && hidden->object == one && hidden != get_own_field_cell(ci, ck));
    ASSERT(lookup_accessible_property(&copied, ci, ck, true).cell == hidden);
    ASSERT(lookup_accessible_property(&original, item, key, true).value == one);
    ASSERT(write_accessible_property(&copied, ci, ck, two) == MSTAT_OK && hidden->object == two);
    ASSERT(get_domain_field_cell(item, key, get_object_access_domain(base))->object == one);
    ASSERT(write_accessible_property(&copied, ci, cp, two) == MSTAT_PROPERTY_IS_CONSTANT);
    field_cell_t *mapped_pending = get_own_field_cell(cr, cpend);
    field_cell_t *mapped_selected = get_own_field_cell(ci, ck);
    ASSERT(mapped_pending && mapped_selected && mapped_pending->domain == mapped_selected->domain
           && mapped_pending->module == mapped_selected->module
           && mapped_pending->module != other_module && mapped_pending->domain != other_domain
           && mapped_pending->pending_initialization);
    function_access_t foreign;
    init_function_access_in_file(&foreign, mapped_pending->module, 8);
    ASSERT(lookup_accessible_property(&foreign, cr, cpend, true).status == MSTAT_UNINITIALIZED);
    clear_function_access(&foreign, true);
    clear_function_access(&original, true);
    clear_function_access(&copied, true);
    DECREF(ck);
    DECREF(cd);
    DECREF(cp);
    DECREF(cprotected);
    DECREF(cpend);
    DECREF(key);
    DECREF(data);
    DECREF(private_key);
    DECREF(protected_key);
    DECREF(pending_key);
    release_access_domain(other_domain);
    release_module_identity(other_module);
    DECREF(base);
    DECREF(left);
    DECREF(right);
    DECREF(item);
    DECREF(array);
    DECREF(view);
    process_execution_leave(parent);
    destroy_process(parent);
    ASSERT(get_inheritance_prototypes(ci).items[0] == cl
           && get_array_elements(copies.items[4]).items[0] == ci);
    release_process_arguments(&arguments);
    collect_garbage(child);
    destroy_process(child);
    return true;
}

bool test_deep_user_argument_copy() {
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child);
    process_execution_enter(parent);
    object_t *root = get_root_object();
    object_t *next_key = create_string_object(parent, STATIC_STRING(U"next"));
    object_t *chain = get_null_object();
    INCREF(chain);
    for (size_t i = 0; i < 12000; ++i) {
        object_t *node = storage(parent, &root, 1);
        ASSERT(create_object_property(node, next_key, chain, true) == MSTAT_OK);
        DECREF(chain);
        chain = node;
    }
    object_t *proto = root;
    INCREF(proto);
    for (size_t i = 0; i < 1000; ++i) {
        object_t *parents[] = {proto, root};
        object_t *node = storage(parent, parents, 2);
        DECREF(proto);
        proto = node;
    }
    object_t *pair[] = {chain, proto};
    object_t *top = create_array_object(parent, (object_array_t){pair, 2});
    process_arguments_t arguments = {0};
    deep_copy_t task = {.parent = parent, .child = child, .chain = top, .arguments = &arguments};
    os_thread_t *deep;
    process_execution_leave(parent);
    ASSERT(create_os_thread(&deep, deep_copy, &task, 256 * 1024) == OS_THREAD_OK);
    ASSERT(join_os_thread(deep, NULL) == OS_THREAD_OK && task.status == PROCESS_ARGUMENTS_OK);
    ASSERT(destroy_os_thread(deep) == OS_THREAD_OK);
    object_array_t values = get_array_elements(process_argument_values(&arguments).items[0]);
    object_t *key = create_string_object(child, STATIC_STRING(U"next"));
    object_t *node = values.items[0];
    for (size_t i = 0; i < 12000; ++i) {
        ASSERT(node->process == child && node->vtbl->type == TYPE_USER_DEFINED_OBJECT);
        node = get_object_property(node, key);
        ASSERT(node);
    }
    ASSERT(node == get_null_object());
    DECREF(key);
    node = values.items[1];
    for (size_t i = 1000; i; --i) {
        ASSERT(node->process == child && get_object_topology(node).size == i);
        object_array_t parents = get_inheritance_prototypes(node);
        ASSERT(parents.size == 2 && parents.items[1] == root);
        node = parents.items[0];
    }
    ASSERT(node == root);
    DECREF(next_key);
    DECREF(chain);
    DECREF(proto);
    DECREF(top);
    destroy_process(parent);
    release_process_arguments(&arguments);
    collect_garbage(child);
    destroy_process(child);
    return true;
}
