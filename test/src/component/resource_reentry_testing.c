/** @file resource_reentry_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Excluded builtin C frames cannot admit nested cleanup or recursive run.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/memory/allocate.h"
#include "model/array.h"
#include "model/builtin_function.h"
#include "model/context.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>
#include <string.h>

static process_t *process;
static bytecode_t *recursive_code;
static bool throwing, request_collection, returned;
static unsigned closed, disposed;

static int close_probe(void *payload) {
    assert(payload == &closed && returned);
    assert(!os_mutex_depth(process->execution_mutex));
    assert(!closed++);
    return -17;
}

static void dispose_probe(void *payload) {
    assert(payload == &closed && closed == 1 && !disposed++);
}

static operation_result_t probe(object_t **args, uint16_t count, thread_t *thread) {
    assert(count == 1 && get_object_integer_value(args[0]).value == 42);
    assert(!thread->gc_call_participant && !gc_call_wait_begin(thread));
    exception_t denied = {0};
    assert(!vm_call_callback(thread, get_null_object(), NULL, NULL, 0, NULL, 0, &denied));
    assert(denied.value == get_exception_invalid_operation());
    clear_exception(&denied);
    assert(!thread->exception.value && !thread->callback_ready);
    gc_session_t *session = process->gc_session;
    gc_participant_t *participant = session->participants;
    assert(participant && participant->thread == thread && participant->blocked == 1);
    assert(!participant->published && os_mutex_depth(process->execution_mutex) == 1);
    size_t roots = process->gc_roots_size, collections = session->collections;
    /* A real C-only model value: INCREF alone is not permission to collect. */
    object_t *hidden = create_array_object(process, (object_array_t){0});
    operation_result_t inserted = insert_array_elements(hidden, 0, args, 1);
    assert(!inserted.is_exception);
    DECREF(inserted.value);
    resource_cleanup_batch_t *outer = model_resource_cleanup_batch(process);
    assert(outer && !outer->head);
    resource_cleanup_task_t *task =
        create_resource_cleanup_task(&closed, close_probe, dispose_probe);
    assert(enqueue_resource_cleanup(outer, &task) && !task);
    resource_cleanup_task_t *pending = outer->head;
    resource_release_scope_t nested = {0};
    enter_resource_release_scope(&nested, process, true);
    assert(!nested.admitted && !model_resource_cleanup_batch(process));
    assert(!pause_resource_release_scope(process));
    if (request_collection) {
        assert(gc_session_request(session));
        assert(gc_session_poll(session) == GC_DEFERRED);
    }
    context_t *context = thread->context;
    instr_index_t pc = thread->instr_id;
    size_t operands = thread->data_stack->size;
    /* run is a host entry, not a synchronous builtin callback bridge. */
    assert(run(process, recursive_code) != 0);
    assert(thread->context == context && thread->instr_id == pc);
    assert(thread->data_stack->size == operands && !thread->exception.value);
    assert(process->gc_session == session && session->collections == collections);
    assert(participant->blocked == 1 && !participant->published);
    assert(os_mutex_depth(process->execution_mutex) == 1);
    assert(process->gc_roots_size == roots && !thread->gc_call_participant);
    resource_cleanup_batch_t inner = leave_resource_release_scope(&nested);
    assert(!inner.head && !inner.tail);
    assert(model_resource_cleanup_batch(process) == outer && outer->head == pending);
    assert(outer->tail == pending && !closed && !disposed);
    object_array_t values = get_array_elements(hidden);
    assert(values.size == 1 && get_object_integer_value(values.items[0]).value == 42);
    returned = true;
    return (operation_result_t){.value = hidden, .is_exception = throwing};
}

static void root_scope_lifetime(void) {
    process_t *p = create_process(), *foreign = create_process();
    object_t *value = create_array_object(p, (object_array_t){0});
    object_t *other = create_array_object(foreign, (object_array_t){0});
    object_t *values[] = {value, value, get_null_object()};
    gc_root_scope_t scope = {0}, nested = {0};
    size_t before = p->gc_roots_size;
    assert(enter_gc_root_scope(&scope, p, values, 3));
    assert(!enter_gc_root_scope(&scope, p, values, 3));
    assert(p->gc_roots_size == before + 3);
    object_t *invalid[] = {value, other};
    assert(!enter_gc_root_scope(&nested, p, invalid, 2));
    assert(!nested.process && !nested.handles && !nested.count);
    assert(p->gc_roots_size == before + 3);
    invalid[1] = NULL;
    assert(!enter_gc_root_scope(&nested, p, invalid, 2));
    assert(p->gc_roots_size == before + 3);
    assert(enter_gc_root_scope(&nested, p, values, 1));
    DECREF(value);
    collect_garbage(p);
    assert(get_array_elements(value).size == 0);
    leave_gc_root_scope(&scope);
    assert(p->gc_roots_size == before + 1);
    collect_garbage(p);
    assert(get_array_elements(value).size == 0);
    leave_gc_root_scope(&nested);
    leave_gc_root_scope(&nested);
    assert(p->gc_roots_size == before);
    assert(enter_gc_root_scope(&scope, p, NULL, 0));
    leave_gc_root_scope(&scope);
    DECREF(other);
    destroy_process(foreign);
    destroy_process(p);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t baseline = get_allocated_memory_size();
    root_scope_lifetime();
    bool forced = !strncmp(argv[1], "forced-", 7);
    request_collection = strncmp(argv[1], "passive-", 8) != 0;
    throwing = strstr(argv[1], "exception") != NULL;
    process = create_process();
    process_execution_enter(process);
    assert(configure_resource_cleanup(process, true, true));
    assert(configure_gc_boundaries(process, forced, true));
    process_execution_leave(process);
    static const builtin_function_t descriptor = {.name = U"reentryProbe", .execute = probe};
    static builtin_function_object_t storage;
    static object_static_string_t key;
    assert(create_object_property(process->main_thread->context->data,
                                  get_static_string_object(&key, descriptor.name),
                                  get_builtin_function_object(&storage, &descriptor),
                                  true)
           == MSTAT_OK);
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    add_instruction(builder, (instruction_t){.opcode = END});
    recursive_code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    builder = create_code_builder();
    uint32_t name = add_string_to_data_segment(data, descriptor.name);
    if (strstr(argv[1], "operator")) {
        object_t *root = get_root_object();
        object_t *receiver = create_user_defined_object(process, (object_array_t){&root, 1});
        assert(receiver);
        static object_static_string_t operator_key, receiver_key;
        assert(create_object_property(receiver,
                                      get_static_string_object(&operator_key, U"+"),
                                      get_builtin_function_object(&storage, &descriptor),
                                      true)
               == MSTAT_OK);
        assert(create_object_property(process->main_thread->context->data,
                                      get_static_string_object(&receiver_key, U"receiver"),
                                      receiver,
                                      true)
               == MSTAT_OK);
        DECREF(receiver);
        uint32_t object_name = add_string_to_data_segment(data, U"receiver");
        add_instruction(builder, (instruction_t){.opcode = VLOAD, .arg1 = object_name});
        add_instruction(builder, (instruction_t){.opcode = ILOAD32, .arg1 = 42});
        add_instruction(builder, (instruction_t){.opcode = ADD});
    } else {
        add_instruction(builder, (instruction_t){.opcode = ILOAD32, .arg1 = 42});
        add_instruction(builder, (instruction_t){.opcode = VLOAD, .arg1 = name});
        add_instruction(builder, (instruction_t){.opcode = CALL, .arg0 = 1});
    }
    add_instruction(builder, (instruction_t){.opcode = END});
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    size_t roots = process->gc_roots_size;
    int status = run(process, code);
    assert((status != 0) == throwing && returned && closed == 1 && disposed == 1);
    thread_t *thread = process->main_thread;
    object_t *value =
        throwing ? thread->exception.value : peek_object_from_stack(thread->data_stack, 0);
    object_array_t values = get_array_elements(value);
    assert(values.size == 1 && get_object_integer_value(values.items[0]).value == 42);
    assert(process->gc_roots_size == roots && !process->gc_session && !process->execution);
    assert(!thread->gc_call_participant && !os_mutex_depth(process->execution_mutex));
    assert(!model_resource_cleanup_batch(process));
    free_bytecode(code);
    free_bytecode(recursive_code);
    destroy_process(process);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
