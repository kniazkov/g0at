/**
 * @file vm.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Goat virtual machine.
 */

#include "vm.h"

#include "builtins/registry.h"
#include "gc.h"
#include "gc_protocol.h"
#include "model/builtin_function.h"
#include "model/byte_array.h"
#include "model/resource_release.h"
#include "standalone_images.h"
#ifdef GOAT_TEST_GC_DISPATCH
#    include "gc_admission_testing.h"
#endif
#include "lib/collections/avl_tree.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/numbers/split64.h"
#include "model/common_methods.h"
#include "model/context.h"
#include "model/function_code.h"
#include "model/lazy.h"
#include "model/module_file_declarations.h"
#include "model/module_files.h"
#include "model/operator.h"
#include "model/process_observer.h"
#include "model/process_observer_endpoint.h"
#include "model/string_builder.h"
#include "model/thread.h"

#include <assert.h>
#include <goat/native_abi.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief The runtime environment for the Goat virtual machine. */
typedef struct {
    /** @brief Pointer to the bytecode being executed. */
    bytecode_t *code;
    /** @brief Standalone entry image when a context has no module-file owner. */
    bytecode_t *entry_code;
    /** @brief Current image owner and its independent descriptor cache. */
    module_files_t *files;
    /** @brief Nonzero if an instruction failed. */
    int status;
    bool function_entry; /**< Host-entry CALL returns to the same sentinel as workers. */
    gc_participant_t *gc_participant;

    size_t gc_extra_lock_depth; /**< Reviewed module initializer lock frames. */
#ifdef GOAT_TEST_GC_DISPATCH
    gc_dispatch_test_t *gc_test;
    context_t *gc_entry_context;
    size_t gc_dispatch_depth;
#endif
} runtime_t;

/**
 * @brief Typedef for functions that execute a single instruction.
 * @return A boolean value indicating whether the virtual machine should continue executing the next
 * instruction (`true`), or halt (`false`).
 */
typedef bool (*instr_executor_t)(runtime_t *runtime, instruction_t instr, thread_t *thread);

/** @brief Shared lifetime state; all executing threads have their own runtime_t. */
struct vm_execution_t {
    bytecode_t *entry_code;
    object_t *entry_scope; /**< Retained standalone entry scope until all threads complete. */
    gc_root_handle_t entry_scope_root; /**< Keeps reservations live during the terminal wait. */
    uint32_t entry_file;
    thread_t
        *first_worker; /**< First worker created during this run; earlier records stay joinable. */
    bool reservations_done;
#ifdef GOAT_TEST_GC_DISPATCH
    gc_dispatch_test_t *gc_request;
    gc_test_park_t *gc_parks;
#endif
    gc_session_t gc_session;
    gc_participant_t gc_main;
    bool gc_runtime;
};

#ifdef GOAT_TEST_GC_DISPATCH
#    include "gc_dispatch_probe.h"
#endif

const bytecode_t *vm_entry_bytecode(const process_t *process, const module_t *module) {
    if (!process || !module)
        return NULL;
    if (module == process->module)
        return process->execution ? process->execution->entry_code : NULL;
    return standalone_image_code(find_standalone_image_module(process, module));
}

/** @brief Only known module wrappers may add recursive execution-lock frames. */
static bool reviewed_cleanup_depth(thread_t *thread, size_t extra) {
    process_t *p = thread->process;
    return thread->initialization_depth == thread->gc_initialization_depth
           && extra == thread->gc_initialization_depth
           && os_mutex_depth(p->execution_mutex) == 1 + extra
           && (extra ? os_mutex_depth(p->initialization_mutex) == extra
                     : !os_mutex_depth(p->initialization_mutex));
}

static bool dispatch_exception(runtime_t *runtime, thread_t *thread, exception_t exception);
static void execute_instructions(runtime_t *runtime, thread_t *thread, bool schedule);
static void finish_resource_cleanup(runtime_t *runtime,
                                    thread_t *thread,
                                    resource_cleanup_batch_t *cleanup,
                                    bool admitted);

/** @brief Loads a string from the bytecode or retrieves it from the cache. */
static object_t *load_string(runtime_t *runtime, process_t *process, uint32_t string_id) {
    if (runtime->files)
        return module_files_string(runtime->files, string_id);
    if (runtime->code != runtime->entry_code)
        return standalone_image_string(process, runtime->code, string_id);
    object_t *string = process->string_cache[string_id];
    if (string == NULL) {
        data_descriptor_t descriptor = runtime->code->data_descriptors[string_id];
        string = create_string_object(
            process,
            (string_value_t){(const gchar_t *)(runtime->code->data + descriptor.offset),
                             descriptor.size / sizeof(gchar_t) - 1,
                             false});
        process->string_cache[string_id] = string;
    }
    return string;
}

/** @brief Executes @ref NOP. */
static bool exec_NOP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref ARG. */
static bool exec_ARG(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->args_count == ARGS_CAPACITY) {
        return false; // bad bytecode
    }
    thread->args[thread->args_count++] = instr.arg1;
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref END. */
static bool exec_END(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return false;
}

/** @brief Executes @ref JUMP. */
static bool exec_JUMP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    thread->instr_id = (instr_index_t)instr.arg1;
    return true;
}

/** @brief Executes @ref JIF. */
static bool exec_JIF(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *obj = pop_object_from_stack(thread->data_stack);
    bool flag = get_object_boolean_value(obj);
    if (flag) {
        thread->instr_id++;
    } else {
        thread->instr_id = (instr_index_t)instr.arg1;
    }
    DECREFIF(obj);
    return true;
}

/** @brief Executes @ref POP. */
static bool exec_POP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *obj = pop_object_from_stack(thread->data_stack);
    DECREFIF(obj);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref DUP. */
static bool exec_DUP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *obj = peek_object_from_stack(thread->data_stack, 0);
    INCREF(obj);
    push_object_onto_stack(thread->data_stack, obj);
    thread->instr_id++;
    return true;
}

/** @brief Retains a source-ordered copy of a group of stack operands. */
static bool exec_DUPN(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_stack_t *stack = thread->data_stack;
    require_object_stack_size(stack, instr.arg1);
    size_t base = stack->size - instr.arg1;
    for (size_t i = 0; i < instr.arg1; i++) {
        object_t *value = stack->objects[base + i];
        INCREF(value);
        push_object_onto_stack(stack, value);
    }
    thread->instr_id++;
    return true;
}

/** @brief Places a result before retained address operands without changing ownership. */
static bool exec_ROTATE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_stack_t *stack = thread->data_stack;
    require_object_stack_size(stack, 1);
    if (instr.arg1 > stack->size - 1)
        fail_stack_underflow();
    size_t base = stack->size - instr.arg1 - 1;
    object_t *value = stack->objects[stack->size - 1];
    memmove(stack->objects + base + 1, stack->objects + base, instr.arg1 * sizeof(*stack->objects));
    stack->objects[base] = value;
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref NIL. */
static bool exec_NIL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    push_object_onto_stack(thread->data_stack, get_null_object());
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref TRUE. */
static bool exec_TRUE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    push_object_onto_stack(thread->data_stack, get_boolean_object(true));
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref FALSE. */
static bool exec_FALSE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    push_object_onto_stack(thread->data_stack, get_boolean_object(false));
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref ILOAD32. */
static bool exec_ILOAD32(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    int32_t value = (int32_t)instr.arg1;
    push_object_onto_stack(thread->data_stack, create_integer_object(thread->process, value));
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref ILOAD64. */
static bool exec_ILOAD64(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->args_count != 1) {
        return false; // bad bytecode
    }
    split64_t s;
    s.parts[0] = thread->args[0];
    s.parts[1] = instr.arg1;
    push_object_onto_stack(thread->data_stack, create_integer_object(thread->process, s.int_value));
    thread->args_count = 0;
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref RLOAD. */
static bool exec_RLOAD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->args_count != 1) {
        return false; // bad bytecode
    }
    split64_t s;
    s.parts[0] = thread->args[0];
    s.parts[1] = instr.arg1;
    push_object_onto_stack(thread->data_stack,
                           create_real_number_object(thread->process, s.real_value));
    thread->args_count = 0;
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref SLOAD. */

static bool exec_SLOAD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *string = load_string(runtime, thread->process, string_id);
    push_object_onto_stack(thread->data_stack, string);
    INCREF(string);
    thread->instr_id++;
    return true;
}

/** @brief Executes a validated byte literal without borrowing image storage. */
static bool exec_BYTELOAD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    const data_descriptor_t *d = runtime->code->data_descriptors + instr.arg1;
    operation_result_t result =
        create_byte_array_literal(thread, runtime->code->data + d->offset, d->size);
    if (result.is_exception)
        return false;
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref CLOAD. */
static bool exec_CLOAD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    push_object_onto_stack(thread->data_stack,
                           create_character_object(thread->process, instr.arg1));
    thread->instr_id++;
    return true;
}

/** @brief A synchronous initializer shares runtime control, not image-local caches. */
typedef struct {
    runtime_t *runtime;
    thread_t *thread;
    bool direct_entry;
    bool gc_reviewed;
    bool gc_executor;
} file_execution_t;

/** @brief Reviewed module entry and direct property preflight may publish this wait.
 * No scope/result has been returned yet. Caller contexts and operands are still
 * ordinary thread roots, and all file scopes belong to the persistent registry.
 */
static void observe_module_wait(void *data, bool waiting) {
    file_execution_t *execution = data;
    if (!execution->gc_reviewed)
        return;
    gc_participant_t *token = execution->runtime->gc_participant;
    if (waiting) {
        if (execution->gc_executor && !gc_participant_unblock(token))
            abort();
        if (!gc_participant_publish(token))
            abort();
        ++token->session->initialization_waiters;
    } else {
        --token->session->initialization_waiters;
        if (!gc_participant_withdraw(token))
            abort();
        if (execution->gc_executor && !gc_participant_block(token))
            abort();
    }
}

/** @brief Wait before property access acquires C-local topology/cell pointers.
 * Receiver/RHS are still stack or context roots. The exact inherited lookup
 * restarts after each observed wait before reusing topology or field pointers.
 */
static bool can_await_vm_scope(runtime_t *runtime, thread_t *thread) {
    gc_participant_t *token = runtime->gc_participant;
    if (!token || token->blocked != 1
        || thread->initialization_depth != thread->gc_initialization_depth
        || os_mutex_depth(thread->process->execution_mutex) != 1 + runtime->gc_extra_lock_depth)
        return false;
    return true;
}

static void
await_vm_scope(runtime_t *runtime, thread_t *thread, object_t *receiver, object_t *key) {
    if (!can_await_vm_scope(runtime, thread))
        return;
    file_execution_t execution = {.runtime = runtime,
                                  .thread = thread,
                                  .gc_reviewed = true,
                                  .gc_executor = true};
    await_accessible_property(&thread->context->access,
                              receiver,
                              key,
                              observe_module_wait,
                              &execution);
}

/** @brief Root popped operands while a reviewed operator lookup waits.
 * Arguments still on the operand stack need no extra root. No handler is
 * selected until the preflight has reacquired the model lock.
 */
static operator_lookup_t lookup_vm_operator(runtime_t *runtime,
                                            thread_t *thread,
                                            object_t *receiver,
                                            object_t *key,
                                            object_t *other) {
    if (receiver->vtbl->type == TYPE_USER_DEFINED_OBJECT && can_await_vm_scope(runtime, thread)) {
        gc_root_handle_t receiver_root = register_gc_root(thread->process, receiver);
        gc_root_handle_t other_root = {0};
        if (other)
            other_root = register_gc_root(thread->process, other);
        if (!receiver_root.serial || (other && !other_root.serial))
            abort();
        await_vm_scope(runtime, thread, receiver, key);
        if ((other_root.serial && !unregister_gc_root(thread->process, other_root))
            || !unregister_gc_root(thread->process, receiver_root))
            abort();
    }
    return lookup_operator_handler(&thread->context->access, receiver, key);
}

/** @brief Preflight only the origin check performed by the selected function.
 * Call owners may already be popped; arguments remain on the operand stack.
 * This scope ends before entering arbitrary builtin or native callback code.
 */
static void
await_vm_call_origin(runtime_t *runtime, thread_t *thread, object_t *function, object_t *receiver) {
    if (!can_await_vm_scope(runtime, thread) || !is_function_object(function)
        || !object_belongs_to_process(thread->process, function)
        || (receiver && !object_belongs_to_process(thread->process, receiver)))
        return;
    const function_access_t *access = get_function_access(function);
    module_file_t *file = NULL;
    if (access) {
        if (thread->process->native_failed)
            return;
        module_files_t *files = find_module_files(thread->process, access->module);
        if (files)
            file = module_files_get(files, access->file_id);
    } else if (receiver)
        file = module_scope_file(receiver);
    if (!file)
        return;
    gc_root_handle_t function_root = register_gc_root(thread->process, function);
    gc_root_handle_t receiver_root = {0};
    if (receiver)
        receiver_root = register_gc_root(thread->process, receiver);
    if (!function_root.serial || (receiver && !receiver_root.serial))
        abort();
    file_execution_t execution = {.runtime = runtime,
                                  .thread = thread,
                                  .gc_reviewed = true,
                                  .gc_executor = true};
    module_file_exception_observed(file, observe_module_wait, &execution);
    if ((receiver_root.serial && !unregister_gc_root(thread->process, receiver_root))
        || !unregister_gc_root(thread->process, function_root))
        abort();
}

/** @brief Detect cycles involving both join and a pending lazy initializer. */
static bool would_deadlock(thread_t *caller, thread_t *target) {
    for (thread_t *cursor = target; cursor;) {
        if (cursor == caller)
            return true;
        /* Publication breaks the dependency even before a waiter wakes up. */
        cursor = cursor->waiting_lazy ? cursor->waiting_lazy->owner : cursor->waiting_for;
    }
    return false;
}

/** @brief A stack slot or a constructor snapshot roots the binding throughout this wait. */
static bool wait_for_lazy(runtime_t *runtime, thread_t *thread, lazy_binding_t *binding) {
    process_t *process = thread->process;
    if (would_deadlock(thread, binding->owner))
        return false;
    gc_participant_t *token = can_await_vm_scope(runtime, thread) ? runtime->gc_participant : NULL;
    thread->waiting_lazy = binding;
    if (token && (!gc_participant_unblock(token) || !gc_participant_publish(token)))
        abort();
    if (broadcast_os_condition(process->threads_changed) != OS_THREAD_OK)
        abort();
    while (binding->owner && !binding->owner->finished && !process_stop_requested(process)
           && !process->native_failed)
        if (wait_os_condition(process->threads_changed, process->execution_mutex) != OS_THREAD_OK)
            abort();
    if (token && (!gc_participant_withdraw(token) || !gc_participant_block(token)))
        abort();
    thread->waiting_lazy = NULL;
    return binding->result.value != NULL;
}

/** @brief Takes one owned result after the ordinary lookup and visibility checks. */
static bool push_read_result(runtime_t *runtime, thread_t *thread, object_t *value) {
    lazy_binding_t *binding = get_lazy_binding(value);
    if (binding) {
        if (binding->owner) {
            push_object_onto_stack(thread->data_stack, value);
            bool ready = wait_for_lazy(runtime, thread, binding);
            value = pop_object_from_stack(thread->data_stack);
            if (!ready) {
                DECREF(value);
                return dispatch_exception(
                    runtime,
                    thread,
                    (exception_t){.value = get_exception_invalid_operation()});
            }
        }
        if (!binding->result.value) {
            enter_lazy_initializer(thread, value);
            return true;
        }
        bool failed = binding->failed;
        exception_t result = retain_exception(binding->result);
        DECREF(value);
        if (failed)
            return dispatch_exception(runtime, thread, result);
        value = result.value;
    }
    push_object_onto_stack(thread->data_stack, value);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref LAZY. The expression starts immediately after this instruction. */
static bool exec_LAZY(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    push_object_onto_stack(thread->data_stack, create_lazy_binding(thread, thread->instr_id + 1));
    thread->instr_id = instr.arg1;
    return true;
}

/** @brief Executes @ref VLOAD. */
static bool exec_VLOAD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    const data_descriptor_t *descriptor = runtime->code->data_descriptors + string_id;
    const gchar_t *name = (const gchar_t *)(runtime->code->data + descriptor->offset);
    object_t *constant = NULL;
    if (descriptor->count == 4 && !MEMCMP(name, U"this", 4) && thread->context->call_receiver) {
        constant = thread->context->call_receiver;
    } else if (descriptor->count == 9 && !MEMCMP(name, U"arguments", 9)) {
        constant = get_context_arguments(thread->context);
        if (!constant)
            return false; /* No current call: invalid bytecode, not an outer lexical binding. */
    } else if (descriptor->count == 8 && !MEMCMP(name, U"__main__", 8)) {
        process_t *process = thread->process;
        constant = get_boolean_object(process->launch_module == thread->context->access.module
                                      && process->launch_file == thread->context->access.file_id);
    } else if (descriptor->count == 7 && !MEMCMP(name, U"__dir__", 7)) {
        constant = thread->process->launch_directory;
        if (!constant)
            constant = create_string_object(thread->process, (string_value_t){0});
    }
    if (constant) {
        INCREF(constant);
        push_object_onto_stack(thread->data_stack, constant);
        thread->instr_id++;
        return true;
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    await_vm_scope(runtime, thread, thread->context->data, key);
    operation_result_t result =
        read_accessible_property(&thread->context->access, thread->context->data, key);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    return push_read_result(runtime, thread, result.value);
}

/** @brief Executes @ref VAR. */
static bool exec_VAR(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    object_t *value = pop_object_from_stack(thread->data_stack);
    field_cell_t *cell = get_own_field_cell(thread->context->data, key);
    bool reserved = cell && cell->pending_initialization && !cell->declaration_id
                    && cell->binding_unit == runtime->code->declaration_unit
                    && cell->is_constant == false;
    model_status_t result = reserved ? initialize_field_cell(thread->context->data, cell, value)
                                     : create_accessible_property(&thread->context->access,
                                                                  thread->context->data,
                                                                  key,
                                                                  value,
                                                                  false);
    DECREF(value);
    if (result != MSTAT_OK)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){
                access_status_result(result, module_scope_failure(thread->context->data)).value,
                result == MSTAT_FAILED_FILE
                    ? retain_exception_trace(
                          module_file_exception(module_scope_file(thread->context->data)).trace)
                    : NULL});
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref CONST. */
static bool exec_CONST(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    object_t *value = pop_object_from_stack(thread->data_stack);
    field_cell_t *cell = get_own_field_cell(thread->context->data, key);
    bool reserved = cell && cell->pending_initialization && !cell->declaration_id
                    && cell->binding_unit == runtime->code->declaration_unit
                    && cell->is_constant == true;
    model_status_t result = reserved ? initialize_field_cell(thread->context->data, cell, value)
                                     : create_accessible_property(&thread->context->access,
                                                                  thread->context->data,
                                                                  key,
                                                                  value,
                                                                  true);
    DECREF(value);
    if (result != MSTAT_OK)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){
                access_status_result(result, module_scope_failure(thread->context->data)).value,
                result == MSTAT_FAILED_FILE
                    ? retain_exception_trace(
                          module_file_exception(module_scope_file(thread->context->data)).trace)
                    : NULL});
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref STORE. */
static bool exec_STORE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    object_t *value = peek_object_from_stack(thread->data_stack, 0);
    await_vm_scope(runtime, thread, thread->context->data, key);
    operation_result_t result = write_accessible_property_result(&thread->context->access,
                                                                 thread->context->data,
                                                                 key,
                                                                 value);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    DECREF(result.value);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref GETPROP. */
static bool exec_GETPROP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    await_vm_scope(runtime, thread, peek_object_from_stack(thread->data_stack, 0), key);
    object_t *obj = pop_object_from_stack(thread->data_stack);
    operation_result_t result = read_accessible_property(&thread->context->access, obj, key);
    DECREF(obj);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    return push_read_result(runtime, thread, result.value);
}

/** @brief Only explicit writes to this use own storage; lexical STORE is unchanged. */
static bool is_current_this(const thread_t *thread, const object_t *object) {
    return object
           == (thread->context->call_receiver ? thread->context->call_receiver
                                              : thread->context->data);
}

/** @brief Executes @ref SETPROP. */
static bool exec_SETPROP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    uint32_t string_id = instr.arg1;
    if (string_id >= runtime->code->data_descriptor_count) {
        return false; // bad bytecode
    }
    object_t *key = load_string(runtime, thread->process, string_id);
    await_vm_scope(runtime, thread, peek_object_from_stack(thread->data_stack, 0), key);
    object_t *obj = pop_object_from_stack(thread->data_stack);
    object_t *value = peek_object_from_stack(thread->data_stack, 0);
    operation_result_t result =
        is_current_this(thread, obj)
            ? write_accessible_own_property_result(&thread->context->access, obj, key, value)
            : write_accessible_property_result(&thread->context->access, obj, key, value);
    DECREF(obj);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    DECREF(result.value);
    thread->instr_id++;
    return true;
}

/** @brief Preflight uses the same property policy and leaves the retained address untouched. */
static bool exec_write_check(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (instr.arg1 >= runtime->code->data_descriptor_count)
        return false;
    object_t *key = load_string(runtime, thread->process, instr.arg1);
    object_t *receiver = instr.opcode == CHECKVAR ? thread->context->data
                                                  : peek_object_from_stack(thread->data_stack, 0);
    await_vm_scope(runtime, thread, receiver, key);
    operation_result_t result =
        instr.opcode != CHECKVAR && is_current_this(thread, receiver)
            ? write_accessible_own_property_result(&thread->context->access, receiver, key, NULL)
            : check_accessible_property_write(&thread->context->access, receiver, key);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    DECREF(result.value);
    thread->instr_id++;
    return true;
}

/** @brief Validates a retained receiver and index tuple without reading the old value. */
static bool exec_CHECKINDEX(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_stack_t *stack = thread->data_stack;
    require_object_stack_size(stack, 1);
    if (instr.arg1 > stack->size - 1)
        fail_stack_underflow();
    size_t receiver_index = stack->size - instr.arg1 - 1;
    operation_result_t result = check_accessible_index_write(
        &thread->context->access,
        stack->objects[receiver_index],
        (object_array_t){stack->objects + receiver_index + 1, instr.arg1});
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    DECREF(result.value);
    thread->instr_id++;
    return true;
}

/** @brief Reserved opcodes remain invalid even after later opcodes extend the table. */
static bool exec_reserved(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    runtime->status = 1;
    return false;
}

static bool execute_selected_operator(runtime_t *runtime,
                                      thread_t *thread,
                                      object_t *receiver,
                                      operator_lookup_t selected,
                                      uint16_t count,
                                      operator_result_policy_t policy);

/** @brief Selects the handler only after all indices and the optional RHS exist. */
static bool execute_index(runtime_t *runtime, instruction_t instr, thread_t *thread, bool store) {
    object_stack_t *stack = thread->data_stack;
    size_t count = instr.arg1;
    /* Avoid overflowing count + receiver + value on 32-bit hosts. */
    require_object_stack_size(stack, store ? 2 : 1);
    if (count > stack->size - (store ? 2 : 1))
        fail_stack_underflow();
    size_t receiver_index = stack->size - count - 1;
    object_t *receiver = stack->objects[receiver_index];
    static object_static_string_t getter_key, setter_key;
    object_t *key = store ? get_static_string_object(&setter_key, U"[]=")
                          : get_static_string_object(&getter_key, U"[]");
    operator_lookup_t selected = lookup_vm_operator(runtime, thread, receiver, key, NULL);
    if (selected.status == OPERATOR_FOUND || selected.status == OPERATOR_ERROR) {
        if (selected.status == OPERATOR_FOUND && count > UINT16_MAX - (store ? 1u : 0u)) {
            clear_operator_lookup(&selected);
            reduce_object_stack(stack, receiver_index - (store ? 1 : 0));
            return dispatch_exception(runtime,
                                      thread,
                                      (exception_t){.value = get_exception_invalid_argument()});
        }
        /* Transfer the receiver's stack reference to the shared dispatcher.
         * Keep the original RHS below the arguments as the assignment result,
         * rooted across synchronous builtins, Goat calls, GC and unwinding. */
        memmove(stack->objects + receiver_index,
                stack->objects + receiver_index + 1,
                count * sizeof(*stack->objects));
        --stack->size;
        if (store) {
            object_t *value = stack->objects[receiver_index - 1];
            INCREF(value);
            push_object_onto_stack(stack, value);
        }
        return execute_selected_operator(
            runtime,
            thread,
            receiver,
            selected,
            selected.status == OPERATOR_FOUND ? (uint16_t)(count + (store ? 1 : 0)) : 0,
            store ? OPERATOR_RESULT_DISCARD : OPERATOR_RESULT_VALUE);
    }
    clear_operator_lookup(&selected);
    /* A property fallback may itself wait on a module. Rebuild the borrowed
     * stack view only after the wait; operands and RHS remain stack roots. */
    if (count == 1
        && (store ? byte_array_property_index(receiver, true)
                  : byte_array_property_index(receiver, false)))
        await_vm_scope(runtime, thread, receiver, stack->objects[receiver_index + 1]);
    object_array_t indices = {stack->objects + receiver_index + 1, count};
    operation_result_t result =
        store && count == 1 && is_current_this(thread, receiver)
                && byte_array_property_index(receiver, true)
            ? write_accessible_own_property_result(&thread->context->access,
                                                   receiver,
                                                   indices.items[0],
                                                   stack->objects[receiver_index - 1])
            : access_index(thread->process,
                           &thread->context->access,
                           receiver,
                           indices,
                           store ? stack->objects[receiver_index - 1] : NULL);
    size_t base = receiver_index - (store ? 1 : 0);
    while (stack->size > base) {
        object_t *operand = pop_object_from_stack(stack);
        DECREF(operand);
    }
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    return push_read_result(runtime, thread, result.value);
}

/** @brief Creates an array from the last arg1 stack values, preserving source order. */
static bool exec_ARRAY(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_stack_t *stack = thread->data_stack;
    require_object_stack_size(stack, instr.arg1);
    size_t base = stack->size - instr.arg1;
    object_t *array = create_array_object(
        thread->process,
        (object_array_t){instr.arg1 ? stack->objects + base : NULL, instr.arg1});
    while (stack->size > base) {
        object_t *value = pop_object_from_stack(stack);
        DECREF(value);
    }
    push_object_onto_stack(stack, array);
    thread->instr_id++;
    return true;
}

/** @brief Executes GETINDEX. */
static bool exec_GETINDEX(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return execute_index(runtime, instr, thread, false);
}

/** @brief Executes SETINDEX. */
static bool exec_SETINDEX(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return execute_index(runtime, instr, thread, true);
}

/** @brief Handles ordinary and operator call failures without hiding backend or language errors. */
static bool finish_call(runtime_t *runtime, thread_t *thread, bool result) {
    if (thread->process->explicit_vm_exit)
        return false;
    if (thread->native_status) {
        thread->process->native_failed = true;
        broadcast_os_condition(thread->process->threads_changed);
        runtime->status = 1;
        return false;
    }
    if (!result && thread->exception.value) {
        exception_t exception = thread->exception;
        thread->exception = (exception_t){0};
        return dispatch_exception(runtime, thread, exception);
    }
    /* A controlled extension's cancelled admission likewise has no result or
       exception. Its reviewed boundary already discarded the late pin. */
    if (!result && process_has_controlled_extension_admission(thread->process)
        && process_stop_requested(thread->process))
        return false;
    /* An accepted native VM exit has no result and no language exception.
       Let the execution loop observe stop without recording a failed call. */
    if (!result && !thread->process->native_terminal_stop)
        runtime->status = 1;
    return result;
}

/** @brief VM-owned operator/constructor call with traced C owners.
 * Actual arguments remain on the stack until the model installs its argument
 * snapshot. Raw model calls and arbitrary builtins do not inherit this permission.
 */
static bool call_vm_operator(runtime_t *runtime,
                             thread_t *thread,
                             object_t *function,
                             object_t *receiver,
                             uint16_t count,
                             operator_result_policy_t policy,
                             instr_index_t resume) {
    await_vm_call_origin(runtime, thread, function, receiver);
    void *saved_participant = thread->gc_call_participant;
    size_t saved_depth = thread->gc_call_extra_lock_depth;
    thread->gc_call_participant = NULL;
    thread->gc_call_extra_lock_depth = 0;
    gc_root_scope_t owners = {0};
    if ((get_function_access(function) || function == get_string_builder_append_function())
        && can_await_vm_scope(runtime, thread)) {
        object_t *values[] = {function, receiver};
        if (!enter_gc_root_scope(&owners, thread->process, values, 2))
            abort();
        thread->gc_call_participant = runtime->gc_participant;
        thread->gc_call_extra_lock_depth = runtime->gc_extra_lock_depth;
    }
    bool result = call_operator_handler(function, receiver, count, policy, resume, thread);
    thread->gc_call_participant = saved_participant;
    thread->gc_call_extra_lock_depth = saved_depth;
    leave_gc_root_scope(&owners);
    return result;
}

/** @brief Consumes the saved receiver and lookup; arguments own their stack references. */
static bool execute_selected_operator(runtime_t *runtime,
                                      thread_t *thread,
                                      object_t *receiver,
                                      operator_lookup_t selected,
                                      uint16_t count,
                                      operator_result_policy_t policy) {
    if (selected.status != OPERATOR_FOUND) {
        exception_t exception = selected.status == OPERATOR_ERROR
                                    ? selected.exception
                                    : (exception_t){.value = get_exception_invalid_operation()};
        selected.exception = (exception_t){0};
        clear_operator_lookup(&selected);
        DECREF(receiver);
        return dispatch_exception(runtime, thread, exception);
    }
    bool result = call_vm_operator(runtime,
                                   thread,
                                   selected.function,
                                   receiver,
                                   count,
                                   policy,
                                   thread->instr_id + 1);
    clear_operator_lookup(&selected);
    DECREF(receiver);
    return finish_call(runtime, thread, result);
}

/** @brief Selects an arithmetic handler after both operands have been evaluated. */
static bool execute_user_operator(runtime_t *runtime,
                                  thread_t *thread,
                                  object_t *receiver,
                                  object_t *key,
                                  uint16_t count) {
    operator_lookup_t selected = lookup_vm_operator(runtime, thread, receiver, key, NULL);
    return execute_selected_operator(runtime,
                                     thread,
                                     receiver,
                                     selected,
                                     count,
                                     OPERATOR_RESULT_VALUE);
}

/** @brief Consumes one operand and transfers its result or exception. */
static bool execute_unary_operation(runtime_t *runtime,
                                    thread_t *thread,
                                    operation_result_t (*operation)(process_t *, object_t *),
                                    object_t *key) {
    object_t *operand = pop_object_from_stack(thread->data_stack);
    if (operand->vtbl->type == TYPE_USER_DEFINED_OBJECT)
        return execute_user_operator(runtime, thread, operand, key, 0);
    operation_result_t result = operation(thread->process, operand);
    DECREF(operand);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref INC. */
static bool exec_INC(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_unary_operation(runtime,
                                   thread,
                                   increment_object,
                                   get_static_string_object(&key, U"++"));
}

/** @brief Executes @ref DEC. */
static bool exec_DEC(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_unary_operation(runtime,
                                   thread,
                                   decrement_object,
                                   get_static_string_object(&key, U"--"));
}

/** @brief Executes @ref UPLUS. */
static bool exec_UPLUS(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_unary_operation(runtime,
                                   thread,
                                   unary_plus_object,
                                   get_static_string_object(&key, U"+"));
}

/** @brief Executes @ref UMINUS. */
static bool exec_UMINUS(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_unary_operation(runtime,
                                   thread,
                                   unary_minus_object,
                                   get_static_string_object(&key, U"-"));
}

/** @brief Consumes operands and transfers the result to the stack or exception handler. */
static bool
execute_binary_operation(runtime_t *runtime,
                         thread_t *thread,
                         operation_result_t (*operation)(process_t *, object_t *, object_t *),
                         object_t *key) {
    /* String/container addition observes the RHS without a callable frame.
     * Both evaluated operands must still be stack roots throughout this wait. */
    if (operation == add_objects && can_await_vm_scope(runtime, thread)) {
        object_t *left = peek_object_from_stack(thread->data_stack, 1);
        object_t *right = peek_object_from_stack(thread->data_stack, 0);
        if ((left->vtbl->type == TYPE_STRING || left->vtbl->type == TYPE_CHARACTER)
            && (right->vtbl->type == TYPE_ARRAY || right->vtbl->type == TYPE_USER_DEFINED_OBJECT)) {
            file_execution_t execution = {.runtime = runtime,
                                          .thread = thread,
                                          .gc_reviewed = true,
                                          .gc_executor = true};
            object_observation_exception_observed(right,
                                                  &thread->context->access,
                                                  observe_module_wait,
                                                  &execution);
        }
    }
    object_t *second = pop_object_from_stack(thread->data_stack);
    object_t *first = pop_object_from_stack(thread->data_stack);
    if (key && first->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        /* Both operands have already run; lookup observes RHS effects on the saved LHS. */
        push_object_onto_stack(thread->data_stack, second);
        return execute_user_operator(runtime, thread, first, key, 1);
    }
    operation_result_t result =
        operation == add_objects
            ? add_objects_with_access(thread->process, first, second, &thread->context->access)
            : operation(thread->process, first, second);
    DECREF(first);
    DECREF(second);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

/** @brief Consumes a value and pushes its truth value or negation. */
static bool boolean_unary(thread_t *thread, bool negate) {
    object_t *value = pop_object_from_stack(thread->data_stack);
    bool result = get_object_boolean_value(value) != negate;
    DECREF(value);
    push_object_onto_stack(thread->data_stack, get_boolean_object(result));
    thread->instr_id++;
    return true;
}

static bool exec_LNOT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *value = pop_object_from_stack(thread->data_stack);
    if (value->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        static object_static_string_t key;
        operator_lookup_t selected =
            lookup_vm_operator(runtime, thread, value, get_static_string_object(&key, U"!"), NULL);
        if (selected.status != OPERATOR_ABSENT)
            return execute_selected_operator(runtime,
                                             thread,
                                             value,
                                             selected,
                                             0,
                                             OPERATOR_RESULT_BOOL);
        clear_operator_lookup(&selected);
    }
    push_object_onto_stack(thread->data_stack, value);
    return boolean_unary(thread, true);
}

static bool exec_BOOL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (!instr.arg0)
        return boolean_unary(thread, false);
    /* LAND/LOR root the early selection below the RHS on the ordinary stack.
     * Scope unwinding and GC therefore use their existing ownership rules. */
    require_object_stack_size(thread->data_stack, 3);
    object_t *right = pop_object_from_stack(thread->data_stack);
    object_t *function = pop_object_from_stack(thread->data_stack);
    object_t *receiver = pop_object_from_stack(thread->data_stack);
    push_object_onto_stack(thread->data_stack, right);
    if ((function == get_null_object() && receiver != get_null_object())
        || (function != get_null_object()
            && (!is_function_object(function)
                || receiver->vtbl->type != TYPE_USER_DEFINED_OBJECT))) {
        DECREF(function);
        DECREF(receiver);
        return dispatch_exception(runtime,
                                  thread,
                                  (exception_t){.value = get_exception_invalid_operation()});
    }
    if (function != get_null_object())
        return execute_selected_operator(
            runtime,
            thread,
            receiver,
            (operator_lookup_t){.status = OPERATOR_FOUND, .function = function},
            1,
            OPERATOR_RESULT_BOOL);
    DECREF(function);
    DECREF(receiver);
    return boolean_unary(thread, false);
}

static bool exec_BNOT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_unary_operation(runtime,
                                   thread,
                                   bitwise_not_object,
                                   get_static_string_object(&key, U"~"));
}

/** @brief Selects before RHS, retaining the call or short-circuiting only on absence. */
static bool logical_jump(runtime_t *runtime, instruction_t instr, thread_t *thread, bool is_or) {
    object_t *value = pop_object_from_stack(thread->data_stack);
    if (value->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        static object_static_string_t and_key, or_key;
        object_t *key = is_or ? get_static_string_object(&or_key, U"||")
                              : get_static_string_object(&and_key, U"&&");
        operator_lookup_t selected = lookup_vm_operator(runtime, thread, value, key, NULL);
        if (selected.status == OPERATOR_FOUND) {
            push_object_onto_stack(thread->data_stack, value);
            push_object_onto_stack(thread->data_stack, selected.function);
            selected.function = NULL;
            clear_operator_lookup(&selected);
            thread->instr_id++;
            return true;
        }
        if (selected.status != OPERATOR_ABSENT)
            return execute_selected_operator(runtime,
                                             thread,
                                             value,
                                             selected,
                                             0,
                                             OPERATOR_RESULT_BOOL);
        clear_operator_lookup(&selected);
    }
    bool truth = get_object_boolean_value(value);
    DECREF(value);
    if (truth == is_or) {
        push_object_onto_stack(thread->data_stack, get_boolean_object(truth));
        thread->instr_id = instr.arg1;
    } else {
        push_object_onto_stack(thread->data_stack, get_null_object());
        push_object_onto_stack(thread->data_stack, get_null_object());
        thread->instr_id++;
    }
    return true;
}

static bool exec_LAND(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return logical_jump(runtime, instr, thread, false);
}

static bool exec_LOR(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return logical_jump(runtime, instr, thread, true);
}

static bool exec_BAND(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    bitwise_and_objects,
                                    get_static_string_object(&key, U"&"));
}

static bool exec_BOR(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    bitwise_or_objects,
                                    get_static_string_object(&key, U"|"));
}

static bool exec_BXOR(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    bitwise_xor_objects,
                                    get_static_string_object(&key, U"^"));
}

static bool exec_SHL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    shift_left_objects,
                                    get_static_string_object(&key, U"<<"));
}

static bool exec_SHR(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    shift_right_objects,
                                    get_static_string_object(&key, U">>"));
}

/** @brief Executes @ref ADD. */
static bool exec_ADD(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    add_objects,
                                    get_static_string_object(&key, U"+"));
}

/** @brief Executes @ref SUB. */
static bool exec_SUB(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    subtract_objects,
                                    get_static_string_object(&key, U"-"));
}

/** @brief Executes @ref MUL. */
static bool exec_MUL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    multiply_objects,
                                    get_static_string_object(&key, U"*"));
}

/** @brief Executes @ref DIVIDE. */
static bool exec_DIVIDE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    divide_objects,
                                    get_static_string_object(&key, U"/"));
}

/** @brief Executes @ref MODULO. */
static bool exec_MODULO(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    modulo_objects,
                                    get_static_string_object(&key, U"%"));
}

/** @brief Executes @ref POWER. */
static bool exec_POWER(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_binary_operation(runtime,
                                    thread,
                                    power_objects,
                                    get_static_string_object(&key, U"**"));
}

/** @brief Selects comparisons without deriving order or bypassing self-comparison handlers. */
static bool execute_comparison(runtime_t *runtime,
                               thread_t *thread,
                               operation_result_t (*operation)(process_t *, object_t *, object_t *),
                               object_t *key,
                               object_t *opposite) {
    object_t *second = pop_object_from_stack(thread->data_stack);
    object_t *first = pop_object_from_stack(thread->data_stack);
    if (first->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        operator_lookup_t selected = lookup_vm_operator(runtime, thread, first, key, second);
        operator_result_policy_t policy = OPERATOR_RESULT_BOOL;
        if (selected.status == OPERATOR_ABSENT && opposite) {
            clear_operator_lookup(&selected);
            selected = lookup_vm_operator(runtime, thread, first, opposite, second);
            policy = OPERATOR_RESULT_NEGATED_BOOL;
        }
        if (selected.status != OPERATOR_ABSENT || !opposite) {
            push_object_onto_stack(thread->data_stack, second);
            return execute_selected_operator(runtime, thread, first, selected, 1, policy);
        }
        /* Both equality properties are absent: retain built-in identity semantics. */
        clear_operator_lookup(&selected);
    }
    operation_result_t result = operation(thread->process, first, second);
    DECREF(first);
    DECREF(second);
    if (result.is_exception)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){result.value, retain_exception_trace(result.trace)});
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref LESS. */
static bool exec_LESS(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_comparison(runtime,
                              thread,
                              is_object_less_than,
                              get_static_string_object(&key, U"<"),
                              NULL);
}

/** @brief Executes @ref LEQ. */
static bool exec_LEQ(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_comparison(runtime,
                              thread,
                              is_object_less_or_equal,
                              get_static_string_object(&key, U"<="),
                              NULL);
}

/** @brief Executes @ref GREATER. */
static bool exec_GREATER(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_comparison(runtime,
                              thread,
                              is_object_greater_than,
                              get_static_string_object(&key, U">"),
                              NULL);
}

/** @brief Executes @ref GREQ. */
static bool exec_GREQ(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key;
    return execute_comparison(runtime,
                              thread,
                              is_object_greater_or_equal,
                              get_static_string_object(&key, U">="),
                              NULL);
}

/** @brief Executes @ref EQUAL. */
static bool exec_EQUAL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key, opposite;
    return execute_comparison(runtime,
                              thread,
                              are_objects_equal,
                              get_static_string_object(&key, U"=="),
                              get_static_string_object(&opposite, U"!="));
}

/** @brief Executes @ref DIFF. */
static bool exec_DIFF(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    static object_static_string_t key, opposite;
    return execute_comparison(runtime,
                              thread,
                              are_objects_not_equal,
                              get_static_string_object(&key, U"!="),
                              get_static_string_object(&opposite, U"=="));
}

/** @brief Executes @ref FUNC. */
static bool exec_FUNC(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *closure = thread->context->data;
    if (thread->args_count < 1)
        fail_stack_underflow();
    instr_index_t first_instr_id = (instr_index_t)thread->args[0];
    uint16_t arg_count = instr.arg0;
    object_t **arg_names = NULL;
    if (arg_count > 0) {
        data_descriptor_t descriptor = runtime->code->data_descriptors[instr.arg1];
        if (arg_count * sizeof(uint32_t) != descriptor.size) {
            return false; // bad bytecode
        }
        const uint32_t *strings = (const uint32_t *)(runtime->code->data + descriptor.offset);
        arg_names = ALLOC(arg_count * sizeof(object_t *));
        for (uint16_t index = 0; index < arg_count; index++) {
            arg_names[index] = load_string(runtime, thread->process, strings[index]);
        }
    }
    object_t *function = create_function_object(
        thread->process,
        arg_names,
        arg_count,
        first_instr_id,
        closure,
        get_bytecode_native_function(runtime->code, thread->instr_id),
        thread->context->native_disabled || thread->context->native_receiver_scope);
    for (size_t i = 0; i < runtime->code->function_count; i++) {
        const bytecode_function_t *body = runtime->code->functions + i;
        if (body->instruction == thread->instr_id) {
            // Validated images guarantee this match; preserve fail-closed
            // evidence even for internally constructed runtime bytecode.
            bool proved = instr.flags == FUNC_FLAG_PARENT_INDEPENDENT
                          && body->body == first_instr_id && body->parameters == instr.arg1
                          && body->parameter_count == instr.arg0;
            set_function_code_identity(function,
                                       bytecode_image_identity(runtime->code),
                                       body->id,
                                       proved);
            break;
        }
    }
    inherit_function_access(get_function_access(function), &thread->context->access);
    preserve_interactive_function_origin(function, runtime->code);
    push_object_onto_stack(thread->data_stack, function);
    thread->args_count = 0;
    thread->instr_id++;
    return true;
}

/** @brief Root C-local call owners before enabling a reviewed blocking implementation.
 * Shared by bytecode calls and worker bootstrap. Arbitrary builtins/operators keep
 * the executor exclusion: merely passing through this wrapper never publishes.
 */
static bool call_with_gc_scope(runtime_t *runtime,
                               thread_t *thread,
                               object_t *func,
                               object_t *receiver,
                               uint16_t count,
                               bool allow_join) {
    gc_root_handle_t callable_root = {0}, receiver_root = {0}, join_argument = {0};
    void *saved_participant = thread->gc_call_participant;
    size_t saved_depth = thread->gc_call_extra_lock_depth;
    bool saved_join = thread->gc_join_ready;
    thread->gc_call_participant = NULL;
    thread->gc_call_extra_lock_depth = runtime->gc_extra_lock_depth;
    thread->gc_join_ready = false;
    gc_participant_t *participant = runtime->gc_participant;
    if (participant) {
        callable_root = register_gc_root(thread->process, func);
        if (!callable_root.serial)
            abort();
        if (receiver) {
            receiver_root = register_gc_root(thread->process, receiver);
            if (!receiver_root.serial)
                abort();
        }
        if (allow_join && func == get_function_join() && count == 1 && participant->blocked == 1
            && os_mutex_depth(thread->process->execution_mutex)
                   == 1 + runtime->gc_extra_lock_depth) {
            join_argument =
                register_gc_root(thread->process, peek_object_from_stack(thread->data_stack, 0));
            if (!join_argument.serial)
                abort();
            thread->gc_join_ready = true;
        }
        if (thread->gc_join_ready || function_accepts_gc_participant(func))
            thread->gc_call_participant = participant;
    }
    await_vm_call_origin(runtime, thread, func, receiver);
    bool result = call_object(func, count, receiver, thread);
    thread->gc_call_participant = saved_participant;
    thread->gc_call_extra_lock_depth = saved_depth;
    thread->gc_join_ready = saved_join;
    if ((join_argument.serial && !unregister_gc_root(thread->process, join_argument))
        || (receiver_root.serial && !unregister_gc_root(thread->process, receiver_root))
        || (callable_root.serial && !unregister_gc_root(thread->process, callable_root)))
        abort();
    return result;
}

/** @brief Executes @ref CALL. */
static bool exec_CALL(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    require_object_stack_size(thread->data_stack, (size_t)instr.arg0 + 1);
    object_t *func = pop_object_from_stack(thread->data_stack);
    if (func->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        static object_static_string_t key;
        return execute_user_operator(runtime,
                                     thread,
                                     func,
                                     get_static_string_object(&key, U"()"),
                                     instr.arg0);
    }
    bool result = call_with_gc_scope(runtime, thread, func, NULL, instr.arg0, true);
    DECREF(func);
    return finish_call(runtime, thread, result);
}

/** @brief Executes @ref CALLM; the receiver sits below the function on the stack. */
static bool exec_CALLM(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    require_object_stack_size(thread->data_stack, (size_t)instr.arg0 + 2);
    object_t *func = pop_object_from_stack(thread->data_stack);
    object_t *receiver = pop_object_from_stack(thread->data_stack);
    if (func->vtbl->type == TYPE_USER_DEFINED_OBJECT) {
        /* A callable property value is its own receiver, not the containing object. */
        static object_static_string_t key;
        DECREF(receiver);
        return execute_user_operator(runtime,
                                     thread,
                                     func,
                                     get_static_string_object(&key, U"()"),
                                     instr.arg0);
    }
    bool result = call_with_gc_scope(runtime, thread, func, receiver, instr.arg0, false);
    DECREF(func);
    DECREF(receiver);
    return finish_call(runtime, thread, result);
}

/** @brief Drops temporaries above a saved context boundary. */
static void trim_to_context(thread_t *thread, context_t *ctx) {
    size_t size = ctx->unwinding_index == BAD_STACK_INDEX ? 0 : ctx->unwinding_index + 1;
    require_object_stack_size(thread->data_stack, size);
    while (thread->data_stack->size > size) {
        object_t *value = pop_object_from_stack(thread->data_stack);
        DECREF(value);
    }
}

/** Termination discards suspended frames without executing Goat catch/finally code.
 * Local native resources must still release exactly once using the reviewed batch.
 * Keep the GC participant until this batch finishes, including worker teardown. */
static void
unwind_explicit_exit(runtime_t *runtime, thread_t *thread, context_t *boundary, size_t stack_size) {
    gc_participant_t *participant = runtime->gc_participant;
    resource_release_scope_t scope = {0};
    enter_resource_release_scope(&scope, thread->process, true);
    if (!gc_participant_block(participant))
        abort();
    while (thread->context && thread->context != boundary)
        thread->context = destroy_context(thread->context);
    while (thread->data_stack->size > stack_size) {
        object_t *value = pop_object_from_stack(thread->data_stack);
        DECREF(value);
    }
    clear_exception(&thread->exception);
    resource_cleanup_batch_t cleanup = leave_resource_release_scope(&scope);
    if (!gc_participant_unblock(participant))
        abort();
    finish_resource_cleanup(runtime, thread, &cleanup, true);
}

/** @brief Takes ownership of a transfer value until cleanup finishes or replaces it. */
static bool start_cleanup(thread_t *thread,
                          context_t *ctx,
                          control_flow_t flow,
                          object_t *value,
                          instr_index_t address) {
    while (thread->context != ctx)
        thread->context = destroy_context(thread->context);
    trim_to_context(thread, ctx);
    ctx->control_flow = FLOW_CLEANUP;
    ctx->pending_flow = flow;
    ctx->pending_value = value;
    ctx->pending_address = address;
    thread->args_count = 0;
    thread->instr_id = ctx->jump_address[0];
    return true;
}

/** @brief Runs intervening cleanups before committing an owned return value. */
static bool return_value(runtime_t *runtime, thread_t *thread, object_t *ret_value) {
    context_t *ctx = thread->context;
    /* Validate the transfer before entering any finally. A top-level return is
       an exception at the return statement, so an enclosing catch must see it
       before its finally runs. Never cross an included file into its caller. */
    context_t *target = ctx;
    while (target && target->control_flow != FLOW_RETURN && !target->file_initialization_boundary)
        target = target->previous;
    if (!target || target->file_initialization_boundary) {
        DECREF(ret_value);
        return dispatch_exception(runtime,
                                  thread,
                                  (exception_t){.value = get_exception_return_outside_function()});
    }
    context_t *next = ctx;
    while (next != target) {
        if (next->control_flow == FLOW_FINALLY)
            return start_cleanup(thread, next, FLOW_RETURN, ret_value, BAD_INSTR_INDEX);
        next = next->previous;
    }
    assert(ctx->ret_value_index != BAD_STACK_INDEX);
    if (target->lazy_initializer)
        finish_lazy_initializer(thread, target, (exception_t){.value = ret_value}, false);
    replace_object_on_stack(thread->data_stack, ret_value, ctx->ret_value_index);
    DECREF(ret_value);
    while (ctx && ctx->control_flow != FLOW_RETURN) {
        if (ctx->unwinding_index != BAD_STACK_INDEX) {
            reduce_object_stack(thread->data_stack, ctx->unwinding_index);
        }
        ctx = destroy_context(ctx);
    }
    assert(ctx != NULL);
    reduce_object_stack(thread->data_stack, ctx->unwinding_index);
    instr_index_t resume = ctx->jump_address[0];
    bool operator_call = ctx->operator_call;
    operator_result_policy_t policy = ctx->operator_policy;
    instr_index_t origin = ctx->operator_origin;
    thread->instr_id = resume;
    thread->context = destroy_context(ctx);
    if (operator_call && !complete_operator_result(thread, policy, origin, resume)) {
        exception_t exception = thread->exception;
        thread->exception = (exception_t){0};
        return dispatch_exception(runtime, thread, exception);
    }
    return true;
}

/** @brief Executes @ref RET. */
static bool exec_RET(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    return return_value(runtime, thread, pop_object_from_stack(thread->data_stack));
}

/** @brief Executes @ref ENTER. */
static bool exec_ENTER(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    thread->context = create_context(thread->process, thread->context, NULL);
    thread->instr_id++;
    return true;
}

/** @brief Resumes a validated constructor chain through ordinary method call frames.
 * The owning object context remains a normal block, so return in its right-hand
 * body still targets the surrounding function. Each constructor gets its own frame.
 */
static bool advance_init_snapshot(runtime_t *runtime, thread_t *thread) {
    context_t *context = thread->context;
    object_array_t functions = get_init_snapshot_functions(context->init_snapshot);
    if (context->init_index == functions.size) {
        destroy_init_snapshot(context->init_snapshot);
        context->init_snapshot = NULL;
        thread->instr_id = context->init_origin + 1;
        context->init_origin = BAD_INSTR_INDEX;
        return true;
    }
    /* Resolve every deferred init before running any constructor. A suspended
     * expression returns to INHERIT, with its published value still rooted by
     * the snapshot. No prototype lookup or initializer is replayed. */
    if (!context->init_index) {
        for (size_t i = 0; i < functions.size; ++i) {
            object_t *candidate = functions.items[i];
            lazy_binding_t *binding = get_lazy_binding(candidate);
            if (!binding)
                continue;
            if (binding->owner && !wait_for_lazy(runtime, thread, binding))
                return dispatch_exception(
                    runtime,
                    thread,
                    (exception_t){.value = get_exception_invalid_operation()});
            if (!binding->result.value) {
                INCREF(candidate);
                enter_lazy_initializer(thread, candidate);
                context_t *frame = thread->context;
                frame->jump_address[0] = context->init_origin;
                frame->operator_call = true;
                frame->operator_policy = OPERATOR_RESULT_DISCARD;
                frame->operator_origin = context->init_origin;
                return true;
            }
            if (binding->failed)
                return dispatch_exception(runtime, thread, retain_exception(binding->result));
            if (!is_function_object(binding->result.value))
                return dispatch_exception(
                    runtime,
                    thread,
                    (exception_t){.value = get_exception_invalid_operation()});
        }
    }
    object_t *function = published_value(functions.items[context->init_index++]);
    bool result = call_vm_operator(runtime,
                                   thread,
                                   function,
                                   get_init_snapshot_receiver(context->init_snapshot),
                                   0,
                                   OPERATOR_RESULT_DISCARD,
                                   context->init_origin);
    /* Synchronous/native completion and suspended VM calls both resume INHERIT.
       On failure the normal unwinder destroys the owner and releases the snapshot. */
    return finish_call(runtime, thread, result);
}

/** @brief Evaluates an explicit prototype list without allocating a Goat array. */
static bool exec_INHERIT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->context->init_snapshot && thread->context->init_origin == thread->instr_id)
        return advance_init_snapshot(runtime, thread);
    if (instr.arg0 > 1 || (!instr.arg0 && instr.arg1 != 1))
        return false;
    object_stack_t *stack = thread->data_stack;
    require_object_stack_size(stack, instr.arg1);
    size_t base = stack->size - instr.arg1;
    object_array_t prototypes = {instr.arg1 ? stack->objects + base : NULL, instr.arg1};
    if (!instr.arg0 && prototypes.items[0]->vtbl->type == TYPE_ARRAY)
        prototypes = get_array_elements(prototypes.items[0]);
    /* Like ordinary object blocks, the constructor retains its lexical environment.
       Explicit prototypes precede that fallback in the existing topological lookup. */
    if (prototypes.size > SIZE_MAX / sizeof(object_t *) - 1)
        abort();
    object_t **parents = ALLOC((prototypes.size + 1) * sizeof(*parents));
    for (size_t i = 0; i < prototypes.size; i++)
        parents[i] = prototypes.items[i];
    parents[prototypes.size] = thread->context->data;
    context_t *context = create_context_with_protos(thread->process,
                                                    thread->context,
                                                    (object_array_t){parents, prototypes.size + 1});
    FREE(parents);
    enable_prototype_shadowing(context->data);
    set_inheritance_prototype_count(context->data, prototypes.size);
    /* Only explicit inheritance grants protected rights. The dynamic receiver and lexical
       lookup topology of an ordinary call must never manufacture privileges. */
    for (size_t i = 0; i < prototypes.size; i++)
        add_protected_object_access(&context->access, prototypes.items[i]);
    context->native_receiver_scope = true;
    while (stack->size > base) {
        object_t *value = pop_object_from_stack(stack);
        DECREF(value);
    }
    thread->context = context;
    init_snapshot_result_t selected = collect_init_snapshot(thread->process, context->data);
    if (selected.exception.value)
        return dispatch_exception(runtime, thread, selected.exception);
    context->init_snapshot = selected.snapshot;
    context->init_origin = thread->instr_id;
    return advance_init_snapshot(runtime, thread);
}

/** @brief Takes an owned snapshot before opening the loop scope. */
static bool exec_SNAPSHOT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *source = pop_object_from_stack(thread->data_stack);
    exception_t failure = module_file_exception(module_scope_file(source));
    if (failure.value) {
        failure = retain_exception(failure);
        DECREF(source);
        return dispatch_exception(runtime, thread, failure);
    }
    object_t *snapshot =
        source->vtbl->type == TYPE_ARRAY
            ? create_array_object(thread->process, get_array_elements(source))
        : source->vtbl->type == TYPE_USER_DEFINED_OBJECT
            ? snapshot_object_keys_with_access(thread->process, source, &thread->context->access)
            : NULL;
    DECREF(source);
    if (!snapshot)
        return dispatch_exception(runtime,
                                  thread,
                                  (exception_t){.value = get_exception_invalid_operation()});
    push_object_onto_stack(thread->data_stack, snapshot);
    thread->instr_id++;
    return true;
}

/** @brief The snapshot stays below the loop stack boundary across continue. */
static bool exec_ITER_NEXT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    object_t *snapshot = peek_object_from_stack(thread->data_stack, 0);
    if (snapshot->vtbl->type != TYPE_ARRAY || thread->context->control_flow != FLOW_LOOP
        || instr.arg1 >= runtime->code->instructions_count) {
        FPRINTF(stderr, "Invalid iteration bytecode.\n");
        runtime->status = 1;
        return false;
    }
    object_array_t elements = get_array_elements(snapshot);
    size_t index = thread->context->iteration_index;
    if (index >= elements.size) {
        thread->instr_id = instr.arg1;
    } else {
        thread->context->iteration_index++;
        INCREF(elements.items[index]);
        push_object_onto_stack(thread->data_stack, elements.items[index]);
        thread->instr_id++;
    }
    return true;
}

/** @brief Opens a scope that can be targeted by break and continue. */
static bool exec_LOOP_ENTER(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    thread->context = create_context(thread->process, thread->context, NULL);
    thread->context->control_flow = FLOW_LOOP;
    thread->context->unwinding_index =
        thread->data_stack->size ? thread->data_stack->size - 1 : BAD_STACK_INDEX;
    thread->instr_id++;
    return true;
}

/** @brief Discards block/try scopes and partial expression values, retaining the loop scope. */
static bool exec_LOOP_JUMP(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (instr.arg1 >= runtime->code->instructions_count)
        goto invalid;
    context_t *target = thread->context;
    while (target && target->control_flow != FLOW_LOOP) {
        if (target->control_flow == FLOW_RETURN || target->file_initialization_boundary)
            goto invalid;
        target = target->previous;
    }
    if (!target)
        goto invalid;
    for (context_t *ctx = thread->context; ctx != target; ctx = ctx->previous)
        if (ctx->control_flow == FLOW_FINALLY)
            return start_cleanup(thread, ctx, FLOW_LOOP, NULL, instr.arg1);
    if (target->unwinding_index == BAD_STACK_INDEX) {
        while (thread->data_stack->size) {
            object_t *value = pop_object_from_stack(thread->data_stack);
            DECREF(value);
        }
    } else {
        if (target->unwinding_index >= thread->data_stack->size)
            goto invalid;
        reduce_object_stack(thread->data_stack, target->unwinding_index);
    }
    while (thread->context != target)
        thread->context = destroy_context(thread->context);
    thread->instr_id = instr.arg1;
    return true;
invalid:
    FPRINTF(stderr, "Invalid loop transfer bytecode.\n");
    runtime->status = 1;
    return false;
}

/** @brief Executes @ref LEAVE. */
static bool exec_LEAVE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    context_t *context = thread->context;
    if (context->file_initialization_boundary) {
        runtime->status = 1;
        return false;
    }
    object_t *object = context->data;
    INCREF(object);
    thread->context = destroy_context(context);
    push_object_onto_stack(thread->data_stack, object);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref RESTORE without producing a block result. */
static bool exec_RESTORE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->context == get_root_context() || thread->context->file_initialization_boundary) {
        runtime->status = 1;
        return false;
    }
    thread->context = destroy_context(thread->context);
    thread->instr_id++;
    return true;
}

/** @brief Executes @ref TRY, saving the stack boundary and handler address. */
static bool exec_TRY(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (instr.arg1 >= runtime->code->instructions_count) {
        runtime->status = 1;
        return false;
    }
    context_t *ctx = create_context(thread->process, thread->context, NULL);
    ctx->control_flow = FLOW_THROW;
    ctx->jump_address[0] = instr.arg1;
    ctx->unwinding_index =
        thread->data_stack->size ? thread->data_stack->size - 1 : BAD_STACK_INDEX;
    thread->context = ctx;
    thread->instr_id++;
    return true;
}

/** @brief Unwinds to a handler, transferring ownership of the thrown object. */
static bool dispatch_exception(runtime_t *runtime, thread_t *thread, exception_t exception) {
    if (!exception.trace)
        exception.trace = capture_exception_trace(thread->context, thread->instr_id);
    if (exception.value == get_exception_uninitialized_declaration()
        && module_initialization_active(thread->process)) {
        string_value_t chain = module_initialization_chain(thread->process, NULL);
        string_builder_t builder;
        init_string_builder(&builder, 0);
        append_static_string(&builder, U"UNINITIALIZED_DECLARATION: ");
        append_string_value(&builder, chain);
        FREE_STRING(chain);
        DECREF(exception.value);
        exception.value =
            create_string_object(thread->process,
                                 (string_value_t){builder.data, builder.length, true});
    }
    context_t *root = get_root_context();
    context_t *handler = thread->context;
    while (handler != root && !handler->file_initialization_boundary && !handler->callback_boundary
           && handler->control_flow != FLOW_THROW && handler->control_flow != FLOW_FINALLY) {
        /* Only a throw escaping the initializer is cached. An inner catch or
         * finally gets the chance to handle or replace it first. */
        if (handler->lazy_initializer)
            finish_lazy_initializer(thread, handler, exception, true);
        handler = handler->previous;
    }
    if (handler->control_flow == FLOW_FINALLY) {
        handler->pending_trace = exception.trace;
        return start_cleanup(thread, handler, FLOW_THROW, exception.value, BAD_INSTR_INDEX);
    }
    size_t size = handler == root || handler->unwinding_index == BAD_STACK_INDEX
                      ? 0
                      : handler->unwinding_index + 1;
    require_object_stack_size(thread->data_stack, size);
    while (thread->context != handler)
        thread->context = destroy_context(thread->context);
    while (thread->data_stack->size > size) {
        object_t *value = pop_object_from_stack(thread->data_stack);
        DECREF(value);
    }
    thread->args_count = 0;
    if (handler == root || handler->file_initialization_boundary || handler->callback_boundary) {
        clear_exception(&thread->exception);
        thread->exception = exception;
        runtime->status = 1;
        return false;
    }
    instr_index_t address = handler->jump_address[0];
    thread->context = destroy_context(handler);
    release_exception_trace(exception.trace);
    push_object_onto_stack(thread->data_stack, exception.value);
    thread->instr_id = address;
    return true;
}

/** @brief Executes @ref THROW; the top value survives stack and context unwinding. */
static bool exec_THROW(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    exception_t exception = {.value = pop_object_from_stack(thread->data_stack)};
    return dispatch_exception(runtime, thread, exception);
}

/** @brief Opens a protected scope with a cleanup address and stack boundary. */
static bool exec_FINALLY_ENTER(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (!exec_TRY(runtime, instr, thread))
        return false;
    thread->context->control_flow = FLOW_FINALLY;
    return true;
}

/** @brief Normal completion also visits cleanup exactly once. */
static bool exec_FINALLY_LEAVE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    if (thread->context->control_flow != FLOW_FINALLY
        || instr.arg1 >= runtime->code->instructions_count) {
        runtime->status = 1;
        return false;
    }
    return start_cleanup(thread, thread->context, FLOW_NORMAL, NULL, instr.arg1);
}

/** @brief Removes cleanup before resuming the suspended transfer. */
static bool exec_FINALLY_END(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    context_t *ctx = thread->context;
    if (ctx->control_flow != FLOW_CLEANUP) {
        runtime->status = 1;
        return false;
    }
    control_flow_t flow = ctx->pending_flow;
    object_t *value = ctx->pending_value;
    const exception_trace_t *trace = ctx->pending_trace;
    instr_index_t address = ctx->pending_address;
    ctx->pending_value = NULL;
    ctx->pending_trace = NULL;
    trim_to_context(thread, ctx);
    thread->context = destroy_context(ctx);
    switch (flow) {
        case FLOW_RETURN:
            return return_value(runtime, thread, value);
        case FLOW_THROW:
            return dispatch_exception(runtime, thread, (exception_t){value, trace});
        case FLOW_LOOP:
            return exec_LOOP_JUMP(runtime, (instruction_t){.arg1 = address}, thread);
        case FLOW_NORMAL:
            thread->instr_id = address;
            return true;
        default:
            DECREFIF(value);
            runtime->status = 1;
            return false;
    }
}

/** @brief Declares a checked field with a file-local binding identity. */
static bool exec_declaration(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    declaration_descriptor_t d;
    if (!get_bytecode_declaration(runtime->code, instr.arg1, &d))
        return false;
    if (!runtime->code->declaration_unit)
        runtime->code->declaration_unit = create_module_identity();
    object_t *key = load_string(runtime, thread->process, d.name);
    object_t *value = pop_object_from_stack(thread->data_stack);
    object_t *storage = thread->context->data;
    bool constant = instr.opcode == DCONST;
    field_cell_t *cell = get_own_field_cell(storage, key);
    bool reserved = cell && cell->pending_initialization
                    && cell->binding_unit == runtime->code->declaration_unit
                    && cell->declaration_id == instr.arg1 + 1;
    model_status_t status =
        reserved
            ? initialize_field_cell(storage, cell, value)
            : create_accessible_property(&thread->context->access, storage, key, value, constant);
    if (status == MSTAT_OK && !reserved) {
        cell = get_own_field_cell(storage, key);
        cell->modifier = (access_modifier_t)d.modifier;
        cell->declaration_id = instr.arg1 + 1;
        cell->binding_unit = retain_module_identity(runtime->code->declaration_unit);
    }
    DECREF(value);
    if (status != MSTAT_OK)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){access_status_result(status, module_scope_failure(storage)).value,
                          status == MSTAT_FAILED_FILE
                              ? retain_exception_trace(
                                    module_file_exception(module_scope_file(storage)).trace)
                              : NULL});
    thread->instr_id++;
    return true;
}

/** @brief Bound reads/writes never resolve an identically named field on the receiver. */
static bool exec_binding(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    declaration_descriptor_t d;
    if (!get_bytecode_declaration(runtime->code, instr.arg1, &d))
        return false;
    if (can_await_vm_scope(runtime, thread)) {
        file_execution_t execution = {.runtime = runtime,
                                      .thread = thread,
                                      .gc_reviewed = true,
                                      .gc_executor = true};
        await_bound_property(&thread->context->access,
                             thread->context->data,
                             runtime->code->declaration_unit,
                             instr.arg1 + 1,
                             observe_module_wait,
                             &execution);
    }
    property_lookup_t found = lookup_bound_property(&thread->context->access,
                                                    thread->context->data,
                                                    runtime->code->declaration_unit,
                                                    instr.arg1 + 1);
    bool check = instr.opcode == CHECKBOUND;
    bool write = instr.opcode == BSTORE || check;
    if (!write && found.status == MSTAT_PROPERTY_NOT_FOUND) {
        found.status = MSTAT_OK;
        found.value = get_null_object();
    }
    if (write && found.status == MSTAT_OK)
        found.status = check ? check_field_cell_write(found.storage, found.cell)
                             : set_field_cell_value(found.storage,
                                                    found.cell,
                                                    peek_object_from_stack(thread->data_stack, 0));
    if (found.status != MSTAT_OK)
        return dispatch_exception(
            runtime,
            thread,
            (exception_t){access_status_result(found.status, found.value).value,
                          found.status == MSTAT_FAILED_FILE
                              ? retain_exception_trace(
                                    module_file_exception(module_scope_file(found.storage)).trace)
                              : NULL});
    if (!write) {
        INCREF(found.value);
        return push_read_result(runtime, thread, found.value);
    }
    thread->instr_id++;
    return true;
}

static bool
execute_module_file(module_file_t *file, context_t *frame, void *data, exception_t *failure) {
    file_execution_t *execution = data;
    runtime_t *runtime = execution->runtime;
    thread_t *thread = execution->thread;
    bytecode_t *caller_code = runtime->code;
    module_files_t *caller_files = runtime->files;
    context_t *caller = thread->context;
    instr_index_t address = thread->instr_id;
    uint32_t args[ARGS_CAPACITY];
    memcpy(args, thread->args, sizeof(args));
    int args_count = thread->args_count;
    int status = runtime->status;
    exception_t saved = thread->exception;
    gc_root_handle_t saved_root = {0};
    if (runtime->gc_participant && saved.value) {
        saved_root = register_gc_root(thread->process, saved.value);
        if (!saved_root.serial)
            abort();
    }
    thread->exception = (exception_t){0};
    size_t stack_size = thread->data_stack->size;
    frame->unwinding_index = stack_size ? stack_size - 1 : BAD_STACK_INDEX;
    thread->context = frame;
    thread->instr_id = module_file_entry(file);
    thread->args_count = 0;
    runtime->status = 0;
    /* Only the outer direct entry is ordinary program execution. A callback
       into that module while an include/import is active remains restricted. */
    bool initializer =
        thread->initialization_depth || frame->module != thread->process->launch_module
        || module_file_id(file) != thread->process->launch_file || !execution->direct_entry;
    if (initializer)
        thread->initialization_depth++;
    size_t saved_lock_depth = runtime->gc_extra_lock_depth;
    bool reviewed = initializer && execution->gc_reviewed;
    if (reviewed) {
        /* frame->previous retains the suspended caller chain, saved_root owns
           the displaced exception, and the registry owns every file scope.
           No other executor exclusion may be silently removed on reentry. */
        if (execution->gc_executor && !gc_participant_unblock(runtime->gc_participant))
            abort();
        ++runtime->gc_participant->session->initializers;
        ++thread->gc_initialization_depth;
        ++runtime->gc_extra_lock_depth;
    }
    /* Direct launch owns no initializer mutex. Remove only the gate's known
       recursive execution-lock frame; arbitrary host recursion is not reviewed.
       Caller/file scopes and the displaced exception already have tracing owners. */
    bool direct_cleanup = thread->process->resource_cleanup_enabled && execution->direct_entry
                          && !initializer && execution->gc_reviewed && saved_lock_depth == 1
                          && os_mutex_depth(thread->process->execution_mutex) == 2
                          && !os_mutex_depth(thread->process->initialization_mutex);
    if (direct_cleanup) {
        process_execution_leave(thread->process);
        runtime->gc_extra_lock_depth = 0;
    }
    /* The reviewed module frame owns no untraced model values. Isolate its
       instruction batches from the suspended INCLUDE/IMPORT executor batch. */
    resource_release_scope_t *outer_cleanup = NULL;
    if (reviewed && thread->process->resource_cleanup_enabled
        && reviewed_cleanup_depth(thread, runtime->gc_extra_lock_depth))
        outer_cleanup = pause_resource_release_scope(thread->process);
    bool saved_direct_input = thread->direct_host_input_wait;
    /* Only this particular outer direct frame owns the extra lock depth.
       Nested module execution must not inherit the host input admission. */
    thread->direct_host_input_wait = execution->direct_entry && !initializer
                                     && !thread->process->gc_session
                                     && os_mutex_depth(thread->process->execution_mutex) == 2
                                     && !os_mutex_depth(thread->process->initialization_mutex);
    execute_instructions(runtime, thread, false);
    if (direct_cleanup && thread->process->explicit_vm_exit)
        unwind_explicit_exit(runtime, thread, frame, stack_size);
    thread->direct_host_input_wait = saved_direct_input;
    resume_resource_release_scope(outer_cleanup);
    if (direct_cleanup) {
        process_execution_enter(thread->process);
        runtime->gc_extra_lock_depth = saved_lock_depth;
    }
    if (reviewed) {
        runtime->gc_extra_lock_depth = saved_lock_depth;
        --thread->gc_initialization_depth;
        --runtime->gc_participant->session->initializers;
        if (execution->gc_executor && !gc_participant_block(runtime->gc_participant))
            abort();
    }
    if (initializer)
        thread->initialization_depth--;
    bool success =
        runtime->status == 0 && !thread->exception.value && !thread->process->native_failed;
    *failure = thread->exception;
    thread->exception = saved;
    if (saved_root.serial && !unregister_gc_root(thread->process, saved_root))
        abort();
    while (thread->context != frame)
        thread->context = destroy_context(thread->context);
    trim_to_context(thread, frame);
    thread->context = caller;
    thread->instr_id = address;
    memcpy(thread->args, args, sizeof(args));
    thread->args_count = args_count;
    runtime->status = status;
    runtime->code = caller_code;
    runtime->files = caller_files;
    return success;
}

/** @brief Both module operators use the same persistent initialization gate. */
static bool execute_file_link(runtime_t *runtime, thread_t *thread, module_file_t *file) {
    if (!file)
        return dispatch_exception(runtime,
                                  thread,
                                  (exception_t){.value = get_exception_invalid_operation()});
    file_execution_t execution = {.runtime = runtime, .thread = thread, .gc_executor = true};
    execution.gc_reviewed =
        runtime->gc_participant && runtime->gc_participant->blocked == 1
        && thread->initialization_depth == thread->gc_initialization_depth
        && os_mutex_depth(thread->process->execution_mutex) == 1 + runtime->gc_extra_lock_depth;
    object_t *scope = NULL;
    exception_t failure = {0};
    module_initialize_status_t status = initialize_module_file_observed(file,
                                                                        thread->context,
                                                                        execute_module_file,
                                                                        &execution,
                                                                        &scope,
                                                                        &failure,
                                                                        observe_module_wait);
    if (thread->native_status || thread->process->native_failed) {
        clear_exception(&thread->exception);
        thread->exception = failure;
        thread->process->native_failed = true;
        runtime->status = 1;
        return false;
    }
    if (status != MODULE_INITIALIZE_OK) {
        if (!failure.value)
            failure.value = get_exception_invalid_operation();
        return dispatch_exception(runtime, thread, failure);
    }
    INCREF(scope);
    push_object_onto_stack(thread->data_stack, scope);
    thread->instr_id++;
    return true;
}

/** @brief Executes a fixed local-file link without opening any source path. */
static bool exec_MODULE_INCLUDE(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    module_files_t *files = find_module_files(thread->process, thread->context->module);
    return execute_file_link(runtime, thread, module_files_get(files, instr.arg1));
}

/** @brief Uses only the consumer's preflighted direct dependency binding. */
static bool exec_MODULE_IMPORT(runtime_t *runtime, instruction_t instr, thread_t *thread) {
    module_files_t *files = find_module_files(thread->process, thread->context->module);
    return execute_file_link(runtime, thread, module_files_import(files, instr.arg1));
}

/** @brief Instruction handlers indexed by the opcode stored in bytecode. */
static const instr_executor_t executors[] = {
    [NOP] = exec_NOP,
    [ARG] = exec_ARG,
    [END] = exec_END,
    [JUMP] = exec_JUMP,
    [JIF] = exec_JIF,
    [POP] = exec_POP,
    [DUP] = exec_DUP,
    [NIL] = exec_NIL,
    [TRUE] = exec_TRUE,
    [FALSE] = exec_FALSE,
    [ILOAD32] = exec_ILOAD32,
    [ILOAD64] = exec_ILOAD64,
    [RLOAD] = exec_RLOAD,
    [SLOAD] = exec_SLOAD,
    [CLOAD] = exec_CLOAD,
    [VLOAD] = exec_VLOAD,
    [VAR] = exec_VAR,
    [CONST] = exec_CONST,
    [STORE] = exec_STORE,
    [GETPROP] = exec_GETPROP,
    [SETPROP] = exec_SETPROP,
    [UPLUS] = exec_UPLUS,
    [UMINUS] = exec_UMINUS,
    [INC] = exec_INC,
    [DEC] = exec_DEC,
    [LNOT] = exec_LNOT,
    [BOOL] = exec_BOOL,
    [BNOT] = exec_BNOT,
    [LAND] = exec_LAND,
    [LOR] = exec_LOR,
    [BAND] = exec_BAND,
    [BOR] = exec_BOR,
    [BXOR] = exec_BXOR,
    [SHL] = exec_SHL,
    [SHR] = exec_SHR,
    [ADD] = exec_ADD,
    [SUB] = exec_SUB,
    [MUL] = exec_MUL,
    [DIVIDE] = exec_DIVIDE,
    [MODULO] = exec_MODULO,
    [POWER] = exec_POWER,
    [LESS] = exec_LESS,
    [LEQ] = exec_LEQ,
    [GREATER] = exec_GREATER,
    [GREQ] = exec_GREQ,
    [EQUAL] = exec_EQUAL,
    [DIFF] = exec_DIFF,
    [FUNC] = exec_FUNC,
    [CALL] = exec_CALL,
    [CALLM] = exec_CALLM,
    [RET] = exec_RET,
    [ENTER] = exec_ENTER,
    [LEAVE] = exec_LEAVE,
    [RESTORE] = exec_RESTORE,
    [TRY] = exec_TRY,
    [THROW] = exec_THROW,
    [GETINDEX] = exec_GETINDEX,
    [SETINDEX] = exec_SETINDEX,
    [ARRAY] = exec_ARRAY,
    [INHERIT] = exec_INHERIT,
    [LOOP_ENTER] = exec_LOOP_ENTER,
    [LOOP_JUMP] = exec_LOOP_JUMP,
    [DUPN] = exec_DUPN,
    [ROTATE] = exec_ROTATE,
    [SNAPSHOT] = exec_SNAPSHOT,
    [ITER_NEXT] = exec_ITER_NEXT,
    [FINALLY_ENTER] = exec_FINALLY_ENTER,
    [FINALLY_LEAVE] = exec_FINALLY_LEAVE,
    [FINALLY_END] = exec_FINALLY_END,
    [DVAR] = exec_declaration,
    [DCONST] = exec_declaration,
    [BLOAD] = exec_binding,
    [BSTORE] = exec_binding,
    [MODULE_INCLUDE] = exec_MODULE_INCLUDE,
    [MODULE_IMPORT] = exec_MODULE_IMPORT,
    [MODULE_MAIN] = exec_reserved,
    [MODULE_DIR] = exec_reserved,
    [CHECKPROP] = exec_write_check,
    [CHECKINDEX] = exec_CHECKINDEX,
    [CHECKVAR] = exec_write_check,
    [CHECKBOUND] = exec_binding,
    [BYTELOAD] = exec_BYTELOAD,
    [LAZY] = exec_LAZY,
};

/** @brief Resolve the current frame after a call, return or exception unwind. */
static bool fetch_instruction(runtime_t *runtime, thread_t *thread, instruction_t *instruction) {
    runtime->files = find_module_files(thread->process, thread->context->module);
    runtime->code =
        runtime->files
            ? module_files_bytecode(runtime->files)
            : standalone_image_code(
                  find_standalone_image_module(thread->process, thread->context->module));
    /* Legacy standalone contexts (including the bootstrap after an uncaught
       exception and synthetic access-domain frames) share the entry image.
       Retained module identities always take precedence and never fall back. */
    if (!runtime->files && !runtime->code)
        runtime->code = runtime->entry_code;
    if (!runtime->code || thread->instr_id >= runtime->code->instructions_count)
        return false;
    *instruction = runtime->code->instructions[thread->instr_id];
    if (instruction->opcode >= sizeof(executors) / sizeof(*executors))
        return false;
    thread->context->instruction = thread->instr_id;
    return true;
}

/** @brief Release the model lock at an existing scheduling transition and reap workers. */
static void schedule_and_reap(process_t *process) {
    thread_t *finished = process->finished_workers;
    process->finished_workers = NULL;
    size_t depth = process_execution_suspend(process);
    /* The detached chain is private to this reaper; all its workers have published
       completion. Their VM records outlive the reaper. No VM work occurs here. */
    for (thread_t *thread = finished; thread; thread = thread->reap_next) {
        os_thread_status_t joined = join_os_thread(thread->worker, NULL);
        os_thread_status_t released = destroy_os_thread(thread->worker);
        if (joined != OS_THREAD_OK || released != OS_THREAD_OK) {
            FPUTS("FATAL: could not reap a finished Goat thread.\n", stderr);
            abort();
        }
    }
    process_execution_resume(process, depth);
    while (finished) {
        thread_t *next = finished->reap_next;
        finished->worker = NULL;
        finished->reap_next = NULL;
        finished = next;
    }
}

/** Drain only after a full instruction/bootstrap call has relinquished C-owned values.
 * Results and exceptions already have traced thread owners. Terminal failure does
 * not invalidate that ownership, but still stops workers and defers GC: cleanup
 * must not rely on further instructions in a stopped Goat process. */
static void finish_resource_cleanup(runtime_t *runtime,
                                    thread_t *thread,
                                    resource_cleanup_batch_t *cleanup,
                                    bool admitted) {
    if (!cleanup->head)
        return;
    process_t *process = thread->process;
    gc_participant_t *participant = runtime->gc_participant;
    if (!admitted || !participant || participant->blocked
        || !reviewed_cleanup_depth(thread, runtime->gc_extra_lock_depth)
        || (runtime->status && !thread->exception.value && !process->native_failed
            && !process_stop_requested(process))
        || process->gc_collecting || !gc_participant_publish(participant))
        abort();
    module_initializer_pause_t pause = {0};
    if (thread->initialization_depth && !pause_module_initializer(process, &pause))
        abort();
    size_t depth = process_execution_suspend(process);
    drain_resource_cleanup_batch(cleanup);
    process_execution_resume(process, depth);
    /* Keep tracing publication until resume has finished its own lock wait. */
    resume_module_initializer(&pause);
    if (!gc_participant_withdraw(participant))
        abort();
}

static bool execute_runtime_instruction(runtime_t *runtime, thread_t *thread, instruction_t instr) {
    gc_participant_t *participant = runtime->gc_participant;
    process_t *process = thread->process;
    /* Each admitted bytecode instruction owns its cleanup scope.
       Reviewed initializers preserve gate ownership while draining; other reentry stays excluded.
       TLS scopes cannot be stolen by a worker while this executor releases the lock. */
    bool cleanup_admitted = process->resource_cleanup_enabled && participant
                            && !participant->blocked && !runtime->status
                            && reviewed_cleanup_depth(thread, runtime->gc_extra_lock_depth);
    resource_release_scope_t cleanup_scope = {0};
    enter_resource_release_scope(&cleanup_scope, process, cleanup_admitted);
    if (participant && !gc_participant_block(participant))
        abort();
    bool flag = executors[instr.opcode](runtime, instr, thread);
    resource_cleanup_batch_t cleanup = leave_resource_release_scope(&cleanup_scope);
    if (participant) {
        if (!gc_participant_unblock(participant))
            abort();
        finish_resource_cleanup(runtime, thread, &cleanup, cleanup_admitted);
        /* An enclosing executor owns any untraced C locals during reentry.
           Only explicitly reviewed module frames adjust the exclusion and lock
           depth; arbitrary reentry and recursive host frames stay excluded. */
        bool safe =
            !participant->blocked && !runtime->status
            && thread->initialization_depth == thread->gc_initialization_depth
            && os_mutex_depth(thread->process->execution_mutex) == 1 + runtime->gc_extra_lock_depth;
        if (thread->process->gc_force_boundaries && !participant->session->requested
            && !gc_session_request(participant->session))
            abort();
        if (safe && !gc_participant_publish(participant))
            abort();
        gc_session_poll(participant->session);
        schedule_and_reap(thread->process);
        if (safe && !gc_participant_withdraw(participant))
            abort();
    }
    if (!participant)
        schedule_and_reap(thread->process);
    return flag;
}

/** @brief Executes one thread; releases the model lock between instructions. */
static void execute_instructions(runtime_t *runtime, thread_t *thread, bool schedule) {
#ifdef GOAT_TEST_GC_DISPATCH
    ++runtime->gc_dispatch_depth;
#endif
    (void)schedule;
    bool flag = true;
    while (flag && !process_stop_requested(thread->process) && !thread->process->native_failed) {
        if ((thread->program_worker || runtime->function_entry)
            && thread->instr_id == BAD_INSTR_INDEX)
            break;
        instruction_t instr;
        if (!fetch_instruction(runtime, thread, &instr)) {
            FPRINTF(stderr, "Invalid bytecode instruction address or opcode.\n");
            runtime->status = 1;
            break;
        }
        flag = execute_runtime_instruction(runtime, thread, instr);
#ifdef GOAT_TEST_GC_DISPATCH
        test_post_array_gc(runtime, thread, schedule, instr, flag);
#endif
    }
#ifdef GOAT_TEST_GC_DISPATCH
    --runtime->gc_dispatch_depth;
#endif
}

object_t *vm_call_callback(thread_t *thread,
                           object_t *callable,
                           object_t *receiver,
                           object_t *const *arguments,
                           uint16_t count,
                           object_t *const *live,
                           size_t live_count,
                           exception_t *failure) {
    process_t *p = thread->process;
    gc_participant_t *participant = thread->gc_call_participant;
    if (!failure || failure->value || failure->trace)
        return NULL;
    if (!thread->callback_ready || !p->execution || !p->resource_cleanup_enabled || !participant
        || participant->blocked != 1 || participant->published
        || !reviewed_cleanup_depth(thread, thread->gc_call_extra_lock_depth)
        || !model_resource_cleanup_batch(p) || !callable || !is_function_object(callable)
        || (count && !arguments) || (live_count && !live) || p->native_failed
        || process_stop_requested(p)) {
        failure->value = get_exception_invalid_operation();
        return NULL;
    }
    gc_root_scope_t owners = {0}, actual = {0}, locals = {0};
    object_t *fixed[] = {callable,
                         receiver ? receiver : get_null_object(),
                         thread->exception.value ? thread->exception.value : get_null_object()};
    if (!enter_gc_root_scope(&owners, p, fixed, 3)
        || !enter_gc_root_scope(&actual, p, arguments, count)
        || !enter_gc_root_scope(&locals, p, live, live_count)) {
        leave_gc_root_scope(&locals);
        leave_gc_root_scope(&actual);
        leave_gc_root_scope(&owners);
        failure->value = get_exception_invalid_argument();
        return NULL;
    }
    context_t *caller = thread->context;
    instr_index_t pc = thread->instr_id;
    size_t stack_size = thread->data_stack->size;
    uint32_t operands[ARGS_CAPACITY];
    memcpy(operands, thread->args, sizeof(operands));
    int operand_count = thread->args_count;
    exception_t saved_exception = thread->exception;
    thread->exception = (exception_t){0};
    bool permission = thread->callback_ready;
    thread->callback_ready = false;
    resource_release_scope_t *outer = pause_resource_release_scope(p);
    if (!outer || !gc_participant_unblock(participant))
        abort();
    runtime_t runtime = {.entry_code = p->execution->entry_code,
                         .gc_participant = participant,
                         .gc_extra_lock_depth = thread->gc_call_extra_lock_depth};
    resource_release_scope_t entry = {0};
    enter_resource_release_scope(&entry, p, true);
    if (!gc_participant_block(participant))
        abort();
    for (size_t i = 0; i < count; ++i) {
        INCREF(arguments[i]);
        push_object_onto_stack(thread->data_stack, arguments[i]);
    }
    bool ok = call_with_gc_scope(&runtime, thread, callable, receiver, count, false);
    if (thread->native_status) {
        p->native_failed = true;
        broadcast_os_condition(p->threads_changed);
        ok = false;
    }
    if (thread->context != caller)
        thread->context->callback_boundary = true;
    resource_cleanup_batch_t batch = leave_resource_release_scope(&entry);
    if (!gc_participant_unblock(participant))
        abort();
    finish_resource_cleanup(&runtime, thread, &batch, true);
    /* Outer builtin permission must not leak into raw operator/model calls in the pump. */
    thread->gc_call_participant = NULL;
    while (ok && thread->context != caller && !thread->exception.value && !p->native_failed
           && !process_stop_requested(p)) {
        instruction_t instr;
        ok = fetch_instruction(&runtime, thread, &instr)
             && execute_runtime_instruction(&runtime, thread, instr);
    }
    resource_release_scope_t finish = {0};
    enter_resource_release_scope(&finish, p, true);
    if (!gc_participant_block(participant))
        abort();
    object_t *result = NULL;
    if (ok && thread->context == caller && !thread->exception.value && !p->native_failed
        && !process_stop_requested(p) && thread->data_stack->size == stack_size + 1)
        result = pop_object_from_stack(thread->data_stack);
    else {
        *failure = thread->exception;
        thread->exception = (exception_t){0};
        if (!failure->value)
            failure->value = get_exception_invalid_operation();
    }
    object_t *results[] = {result ? result : get_null_object(),
                           failure->value ? failure->value : get_null_object()};
    gc_root_scope_t returned = {0};
    if (!enter_gc_root_scope(&returned, p, results, 2))
        abort();
    while (thread->context != caller)
        thread->context = destroy_context(thread->context);
    while (thread->data_stack->size > stack_size) {
        object_t *discarded = pop_object_from_stack(thread->data_stack);
        DECREF(discarded);
    }
    thread->exception = saved_exception;
    thread->instr_id = pc;
    memcpy(thread->args, operands, sizeof(operands));
    thread->args_count = operand_count;
    batch = leave_resource_release_scope(&finish);
    if (!gc_participant_unblock(participant))
        abort();
    runtime.status = 0;
    finish_resource_cleanup(&runtime, thread, &batch, true);
    if (!gc_participant_block(participant))
        abort();
    resume_resource_release_scope(outer);
    thread->callback_ready = permission;
    thread->gc_call_participant = participant;
    leave_gc_root_scope(&returned);
    leave_gc_root_scope(&locals);
    leave_gc_root_scope(&actual);
    leave_gc_root_scope(&owners);
    return result;
}

/** @brief Completes one equal program thread, with the model lock held. */
static void complete_program_thread(thread_t *thread, int status) {
    if (thread->program_worker) {
        /* Only the successful top result belongs to the retained completion record.
           Transfer this owned edge before dropping the working stack and contexts. */
        if (!thread->exit_observer && !status && !thread->native_status && !thread->exception.value
            && !process_stop_requested(thread->process) && !thread->process->native_failed
            && thread->data_stack->size)
            thread->completion_value = pop_object_from_stack(thread->data_stack);
        discard_thread_work(thread);
        /* Reuse the existing GC stack-root enumeration with a fixed-size view.
           The view owns no heap; completion_value is its only possible item. */
        thread->completion_stack = (object_stack_t){.objects = &thread->completion_value,
                                                    .size = thread->completion_value != NULL,
                                                    .capacity = 1};
        thread->data_stack = &thread->completion_stack;
        thread->reap_next = thread->process->finished_workers;
        thread->process->finished_workers = thread;
    } else {
        /* Entry context and stack are host-owned across runs (including the REPL).
           Its constructors cannot resume after completion. */
        for (context_t *ctx = thread->context; ctx && ctx != get_root_context();
             ctx = ctx->previous) {
            destroy_init_snapshot(ctx->init_snapshot);
            ctx->init_snapshot = NULL;
        }
    }
#ifdef GOAT_TEST_GC_DISPATCH
    gc_test_assert_unparked(thread);
#endif
    assert(!thread->waiting_for && !thread->waiting_lazy);
    thread->execution_status = status;
    thread->finished = true;
    if (thread->exit_observer) {
        /* The callback's return value is not a join result; the original
           child remains rooted through the entire real worker lifetime. */
        finish_process_observer(thread->process, thread->exit_observer);
        thread->exit_observer = NULL;
    }
    assert(thread->process->active_threads);
    --thread->process->active_threads;
    if (!thread->process->active_threads) {
        seal_process_observer_epoch(thread->process);
        cancel_pending_process_observers(thread->process);
    }
    refresh_process_native_quarantine(thread->process);
    broadcast_os_condition(thread->process->threads_changed);
}

/** One ordinary CALL, with a sentinel return boundary and an owned callable.
 * Applies the same bootstrap and cleanup for OS workers and cold host entry.
 */
static void execute_entry_call(runtime_t *runtime,
                               thread_t *thread,
                               object_t *function,
                               uint16_t argument_count,
                               context_t *boundary,
                               size_t stack_size) {
    process_t *process = thread->process;
    /* A normal CALL increments or saves PC+1. This sentinel is the worker's
       ordinary function-return boundary, independent of the entry file. */
    thread->instr_id = BAD_INSTR_INDEX - 1;
    /* Bootstrap is a complete call scope even before the first VM instruction.
       The function root outlives native callbacks; arguments remain stack roots
       or are independently rooted by the reviewed builtin implementation. */
    bool cleanup_admitted = process->resource_cleanup_enabled && runtime->gc_participant
                            && !runtime->gc_participant->blocked && !thread->initialization_depth
                            && os_mutex_depth(process->execution_mutex) == 1;
    resource_release_scope_t cleanup_scope = {0};
    enter_resource_release_scope(&cleanup_scope, process, cleanup_admitted);
    if (runtime->gc_participant && !gc_participant_block(runtime->gc_participant))
        abort();
    bool started = !process_stop_requested(process) && !process->native_failed
                   && call_with_gc_scope(runtime, thread, function, NULL, argument_count, true);
    DECREF(function);
    resource_cleanup_batch_t cleanup = leave_resource_release_scope(&cleanup_scope);
    if (runtime->gc_participant && !gc_participant_unblock(runtime->gc_participant))
        abort();
    if (thread->native_status) {
        process->native_failed = true;
        broadcast_os_condition(process->threads_changed);
    }
    /* static_call has released every C argument and put its result/exception in
       thread roots. The startup callable is gone too. Complete this private batch
       before starting VM code or publishing worker completion to join(). */
    finish_resource_cleanup(runtime, thread, &cleanup, cleanup_admitted);
    if (started)
        execute_instructions(runtime, thread, false);
    else if (!process_stop_requested(process)) {
        if (!thread->exception.value && !thread->native_status)
            thread->exception.value = get_exception_invalid_operation();
        runtime->status = 1;
    }
    if (cleanup_admitted && process->explicit_vm_exit)
        unwind_explicit_exit(runtime, thread, boundary, stack_size);
}

/** @brief OS worker bootstrap reuses ordinary VM/native function dispatch. */
static void *program_thread_entry(void *data) {
    thread_t *thread = data;
    process_t *process = thread->process;
    process_execution_enter(process);
    runtime_t runtime = {.code = process->execution->entry_code,
                         .entry_code = process->execution->entry_code};
    gc_participant_t participant = {0};
    if (process->execution->gc_runtime) {
        if (!gc_participant_enter(&process->execution->gc_session, thread, &participant))
            abort();
        runtime.gc_participant = &participant;
    }
    object_t *function = thread->start_function;
    thread->start_function = NULL;
    execute_entry_call(&runtime,
                       thread,
                       function,
                       thread->start_argument_count,
                       get_root_context(),
                       0);
    if (participant.session && !gc_participant_leave(&participant))
        abort();
    // If this is the last runnable thread, settle before allowing a pinned
    // foreign activation to become the host's only remaining work.
    if (process->active_threads == process->foreign_activations + 1)
        settle_process_exit_output(process);
    complete_program_thread(thread, runtime.status);
    process_execution_leave(process);
    return NULL;
}

/** Shared admission for ordinary spawn and onExit; the caller holds the
 * model lock throughout. A real worker is counted before its OS lane starts.
 * Return a static exception object on refusal, or NULL on success. */
static object_t *admit_program_worker(process_t *process,
                                      object_t *callable,
                                      object_t *const *arguments,
                                      uint16_t count,
                                      process_observer_registration_t *observer,
                                      thread_t **admitted) {
    assert(process && admitted && os_mutex_depth(process->execution_mutex));
    *admitted = NULL;
    if (!process->execution || !process->active_threads || process_stop_requested(process)
        || process->native_failed)
        return get_exception_invalid_operation();
    if (!object_belongs_to_process(process, callable) || callable->vtbl->call == stub_call
        || !objects_belong_to_process(process, (object_array_t){arguments, count}))
        return get_exception_invalid_argument();
    struct vm_execution_t *execution = process->execution;
    if (execution->entry_scope && !execution->reservations_done) {
        /* No competing program thread exists before this publication point.
           Preserve legacy single-thread declaration/shadowing behavior while
           ensuring the first observer sees every pending entry-file cell. */
        if (!prepare_remaining_file_scope_declarations(execution->entry_code,
                                                       execution->entry_file,
                                                       execution->entry_scope))
            return get_exception_invalid_operation();
        execution->reservations_done = true;
    }
    /* This stop check is worker admission's linearization point. From here
       until counted or rolled back the model lock remains held. A concurrent
       stop cannot reap an unregistered worker or start stopped user code. */
    if (process_stop_requested(process))
        return get_exception_invalid_operation();
    thread_t *thread = create_thread(process, create_context(process, get_root_context(), NULL));
    thread->program_worker = true;
    thread->exit_observer = observer;
    thread->start_function = callable;
    INCREF(callable);
    thread->start_argument_count = count;
    for (uint16_t i = 0; i < count; ++i) {
        INCREF(arguments[i]);
        push_object_onto_stack(thread->data_stack, arguments[i]);
    }
    ++process->active_threads;
    os_thread_status_t (*launch)(os_thread_t **, os_thread_function_t, void *, size_t) =
        observer && process->observer_worker_launch ? process->observer_worker_launch
                                                    : create_os_thread;
    if (launch(&thread->worker, program_thread_entry, thread, 0) != OS_THREAD_OK) {
        --process->active_threads;
        /* The publisher retains the event on refusal, not a fictitious
           thread. The actual child terminal code still gets published. */
        thread->exit_observer = NULL;
        destroy_thread(thread);
        return get_exception_invalid_operation();
    }
    if (!execution->first_worker)
        execution->first_worker = thread;
    *admitted = thread;
    return NULL;
}

operation_result_t spawn_program_thread(thread_t *caller,
                                        object_t *callable,
                                        object_t *const *arguments,
                                        uint16_t count) {
    /* Raw model calls still fail normally outside an actual VM run. Do not
       enter the scheduler (or inspect mutable execution state) without the
       model lock. The internal observer admission keeps its stronger assert. */
    if (!os_mutex_depth(caller->process->execution_mutex) || caller->initialization_depth)
        return operation_exception(get_exception_invalid_operation());
    thread_t *admitted = NULL;
    object_t *error =
        admit_program_worker(caller->process, callable, arguments, count, NULL, &admitted);
    if (error)
        return operation_exception(error);
    return operation_success(create_integer_object(caller->process, (int64_t)admitted->id));
}

bool spawn_process_observer_worker(process_t *parent,
                                   process_observer_registration_t *registration,
                                   object_t *callback,
                                   object_t *child) {
    assert(registration);
    thread_t *admitted = NULL;
    return !admit_program_worker(parent, callback, &child, 1, registration, &admitted);
}

operation_result_t join_program_thread(thread_t *caller, uint64_t id) {
    process_t *process = caller->process;
    if (caller->initialization_depth || !process->execution)
        return operation_exception(get_exception_invalid_operation());
    thread_t *target = process->main_thread;
    do {
        if (target->id == id)
            break;
        target = target->next;
    } while (target != process->main_thread);
    if (target->id != id)
        return operation_exception(get_exception_invalid_argument());
    if (would_deadlock(caller, target))
        return operation_exception(get_exception_invalid_operation());
    gc_participant_t *participant = caller->gc_join_ready ? caller->gc_call_participant : NULL;
    if (participant && participant->thread != caller)
        participant = NULL;
    caller->gc_join_ready = false;
    caller->waiting_for = target;
    if (broadcast_os_condition(process->threads_changed) != OS_THREAD_OK)
        abort();
    if (participant
        && (!gc_participant_unblock(participant) || !gc_participant_publish(participant)))
        abort();
    while (!target->finished && !process_stop_requested(process) && !process->native_failed)
        wait_os_condition(process->threads_changed, process->execution_mutex);
    if (participant
        && (!gc_participant_withdraw(participant) || !gc_participant_block(participant)))
        abort();
    caller->waiting_for = NULL;
    if (process->native_failed)
        return operation_success(get_null_object());
    if (process_stop_requested(process))
        return operation_success(get_null_object());
    if (target->exception.value) {
        target->failure_observed = true;
        INCREF(target->exception.value);
        return (operation_result_t){target->exception.value, true, target->exception.trace};
    }
    if (target->execution_status || target->native_status)
        return operation_exception(get_exception_invalid_operation());
    object_t *value = target->program_worker     ? target->completion_value
                      : target->data_stack->size ? peek_object_from_stack(target->data_stack, 0)
                                                 : NULL;
    if (!value)
        value = get_null_object();
    INCREF(value);
    return operation_success(value);
}

/** @brief Wait for the last program thread, including descendants created meanwhile.
 * Records stay in the existing circular list for GC, diagnostics and join results.
 */
static int finish_program_threads(process_t *process, thread_t *entry, int status) {
    complete_program_thread(entry, status);
    gc_participant_t *participant =
        process->execution->gc_runtime && os_mutex_depth(process->execution_mutex) == 1
            ? &process->execution->gc_main
            : NULL;
    if (participant && !gc_participant_publish(participant))
        abort();
    while (process->active_threads) {
        // Entry may be the last runnable thread before an uncancellable host
        // activation. Publishing GC roots above permits a lock-free wait.
        if (process->active_threads == process->foreign_activations)
            settle_process_exit_output(process);
        // Settlement releases the lock: a late adapter can complete meanwhile.
        if (process->active_threads)
            wait_os_condition(process->threads_changed, process->execution_mutex);
    }
    // Keep the active-run guard and the published GC state until output settles.
    settle_process_exit_output(process);
    if (participant && !gc_participant_withdraw(participant))
        abort();
    if (entry->failure_observed && entry->exception.value && !entry->native_status)
        status = 0;
    if (process->finished_workers)
        schedule_and_reap(process);
    for (thread_t *thread = process->execution->first_worker; thread && thread != entry;
         thread = thread->next) {
        if (thread->native_status
            || ((thread->execution_status || thread->exception.value)
                && !thread->failure_observed)) {
            status = 1;
            if (!entry->exception.value && thread->exception.value) {
                entry->exception = retain_exception(thread->exception);
                thread->failure_observed = true;
            }
        }
    }
    if (process->native_failed)
        status = 1;
    if (process->execution->entry_scope_root.serial
        && !unregister_gc_root(process, process->execution->entry_scope_root))
        abort();
    DECREFIF(process->execution->entry_scope);
    process->execution = NULL;
    return status;
}

/** @brief Standalone-image fallback cache; module images own separate caches. */
static void prepare_string_cache(process_t *proc, bytecode_t *code) {
    proc->string_cache_size = code->data_descriptor_count;
    proc->string_cache =
        proc->string_cache_size ? CALLOC(proc->string_cache_size * sizeof(object_t *)) : NULL;
}

static void finish_string_cache(process_t *proc) {
    for (size_t index = 0; index < proc->string_cache_size; index++)
        DECREFIF(proc->string_cache[index]);
    FREE(proc->string_cache);
    proc->string_cache = NULL;
    proc->string_cache_size = 0;
    proc->gc_run_end_observation = proc->gc_statistics != NULL;
    collect_garbage(proc);
    proc->gc_run_end_observation = false;
}

#ifdef GOAT_TEST_GC_DISPATCH
static int run_standalone(process_t *proc, bytecode_t *code, gc_dispatch_test_t *request) {
#else
int run(process_t *proc, bytecode_t *code) {
#endif
    process_execution_enter(proc);
    if (proc->execution || proc->gc_session || proc->native_failed) {
        process_execution_leave(proc);
        return 1;
    }
    struct vm_execution_t execution = {.entry_code = code};
    bool runtime_gc =
        proc->gc_force_boundaries || proc->gc_policy.enabled || proc->resource_cleanup_enabled;
#ifdef GOAT_TEST_GC_DISPATCH
    if (request) {
        gc_test_begin_run(proc, &execution, request);
        runtime_gc = false;
    }
#endif
    execution.gc_runtime = runtime_gc;
    if (runtime_gc) {
        if (!gc_session_begin(&execution.gc_session, proc, true)
            || !gc_participant_enter(&execution.gc_session, proc->main_thread, &execution.gc_main))
            abort();
    }
    proc->execution = &execution;
    proc->active_threads = 1;
    proc->main_thread->finished = false;
    proc->main_thread->failure_observed = false;
    proc->main_thread->execution_status = 0;
    proc->main_thread->native_status = 0;
    FREE(proc->main_thread->native_diagnostic);
    proc->main_thread->native_diagnostic = NULL;
    runtime_t runtime = {.code = code,
                         .entry_code = code,
                         .gc_participant = runtime_gc ? &execution.gc_main : NULL};
#ifdef GOAT_TEST_GC_DISPATCH
    runtime.gc_test = request;
    runtime.gc_entry_context = proc->main_thread->context;
#endif
    prepare_string_cache(proc, code);
    thread_t *thread = proc->main_thread;
    if (thread->context->file_initialization_boundary)
        thread->context->unwinding_index =
            thread->data_stack->size ? thread->data_stack->size - 1 : BAD_STACK_INDEX;
    if (proc->launch_module == thread->context->module
        && proc->launch_file == thread->context->access.file_id && code->file_count) {
        execution.entry_scope = thread->context->data;
        execution.entry_file = proc->launch_file;
        INCREF(execution.entry_scope);
        if (execution.gc_runtime) {
            execution.entry_scope_root = register_gc_root(proc, execution.entry_scope);
            if (!execution.entry_scope_root.serial)
                abort();
        }
    }
    context_t *entry_context = thread->context;
    size_t entry_stack_size = thread->data_stack->size;
    execute_instructions(&runtime, thread, true);
    if (proc->explicit_vm_exit && proc->resource_cleanup_enabled && runtime.gc_participant
        && reviewed_cleanup_depth(thread, runtime.gc_extra_lock_depth))
        unwind_explicit_exit(&runtime, thread, entry_context, entry_stack_size);
    int status = finish_program_threads(proc, thread, runtime.status);
    if (execution.gc_session.process) {
#ifdef GOAT_TEST_GC_DISPATCH
        gc_test_finish_run(&execution);
#endif
        if (!gc_participant_leave(&execution.gc_main) || !gc_session_end(&execution.gc_session))
            abort();
    }
    finish_string_cache(proc);
    int result = proc->explicit_vm_exit         ? process_stop_code(proc)
                 : proc->native_failed          ? 1
                 : process_stop_requested(proc) ? process_stop_code(proc)
                                                : status;
    process_execution_leave(proc);
    return result;
}

int run_vm_function_entry(process_t *proc,
                          bytecode_t *code,
                          object_t *function,
                          object_t *const *arguments,
                          uint16_t count,
                          bool native_disabled) {
    if (!proc || !code || !function || function->process != proc || !proc->native_vm_exit
        || !objects_belong_to_process(proc, (object_array_t){arguments, count}))
        return 1;
    process_execution_enter(proc);
    thread_t *thread = proc->main_thread;
    if (proc->execution || proc->gc_session || proc->native_failed || proc->active_threads
        || !thread || thread->data_stack->size || thread->exception.value
        || !resolve_parent_independent_function(function, code)) {
        process_execution_leave(proc);
        return 1;
    }
    if (process_stop_requested(proc)) {
        int stopped = process_stop_code(proc);
        process_execution_leave(proc);
        return stopped;
    }
    struct vm_execution_t execution = {.entry_code = code,
                                       .gc_runtime = proc->gc_force_boundaries
                                                     || proc->gc_policy.enabled
                                                     || proc->resource_cleanup_enabled};
    if (execution.gc_runtime
        && (!gc_session_begin(&execution.gc_session, proc, true)
            || !gc_participant_enter(&execution.gc_session, thread, &execution.gc_main)))
        abort();
    proc->execution = &execution;
    proc->active_threads = 1;
    thread->finished = false;
    thread->failure_observed = false;
    thread->execution_status = 0;
    thread->native_status = 0;
    FREE(thread->native_diagnostic);
    thread->native_diagnostic = NULL;
    runtime_t runtime = {.code = code,
                         .entry_code = code,
                         .function_entry = true,
                         .gc_participant = execution.gc_runtime ? &execution.gc_main : NULL};
    if (!find_module_files(proc, get_object_module(function)))
        prepare_string_cache(proc, code);
    context_t *boundary = thread->context;
    boundary->native_disabled = native_disabled;
    for (uint16_t i = 0; i < count; ++i) {
        INCREF(arguments[i]);
        push_object_onto_stack(thread->data_stack, arguments[i]);
    }
    INCREF(function);
    execute_entry_call(&runtime, thread, function, count, boundary, 0);
    int status = finish_program_threads(proc, thread, runtime.status);
    if (execution.gc_runtime
        && (!gc_participant_leave(&execution.gc_main) || !gc_session_end(&execution.gc_session)))
        abort();
    finish_string_cache(proc);
    int result = proc->explicit_vm_exit         ? process_stop_code(proc)
                 : proc->native_failed          ? 1
                 : process_stop_requested(proc) ? process_stop_code(proc)
                                                : status;
    process_execution_leave(proc);
    return result;
}

int run_module_file(process_t *proc, module_file_t *file) {
    if (!proc || !file || module_file_process(file) != proc || proc->native_failed)
        return 1;
    if (!proc->native_vm_exit && process_stop_requested(proc))
        return process_stop_code(proc);
    process_execution_enter(proc);
    if (proc->execution || proc->gc_session || proc->native_failed) {
        process_execution_leave(proc);
        return 1;
    }
    if (proc->native_vm_exit && process_stop_requested(proc)) {
        int stopped = process_stop_code(proc);
        process_execution_leave(proc);
        return stopped;
    }
    bytecode_t *code = module_file_bytecode(file);
    struct vm_execution_t program = {.entry_code = code,
                                     .gc_runtime = proc->gc_force_boundaries
                                                   || proc->gc_policy.enabled
                                                   || proc->resource_cleanup_enabled};
    if (program.gc_runtime) {
        if (!gc_session_begin(&program.gc_session, proc, true)
            || !gc_participant_enter(&program.gc_session, proc->main_thread, &program.gc_main))
            abort();
    }
    proc->execution = &program;
    proc->active_threads = 1;
    proc->main_thread->finished = false;
    proc->main_thread->failure_observed = false;
    proc->main_thread->execution_status = 0;
    proc->main_thread->native_status = 0;
    FREE(proc->main_thread->native_diagnostic);
    proc->main_thread->native_diagnostic = NULL;
    runtime_t runtime = {.code = code,
                         .entry_code = code,
                         .gc_participant = program.gc_runtime ? &program.gc_main : NULL};
    thread_t *thread = proc->main_thread;
    file_execution_t execution = {.runtime = &runtime, .thread = thread};
    object_t *scope = NULL;
    exception_t failure = {0};
    module_files_t *launch = find_module_files(proc, proc->launch_module);
    bool direct = launch && module_files_get(launch, proc->launch_file) == file;
    execution.direct_entry = direct;
    execution.gc_reviewed = runtime.gc_participant && os_mutex_depth(proc->execution_mutex) == 1;
    if (direct) {
        /* initialize_module_file_direct adds one reviewed lock frame. Its scope and
           caller remain roots; recursive embedding-host frames are still excluded. */
        runtime.gc_extra_lock_depth = 1;
        program.entry_scope = module_file_scope(file);
        program.entry_file = module_file_id(file);
        INCREF(program.entry_scope);
        if (program.gc_runtime) {
            program.entry_scope_root = register_gc_root(proc, program.entry_scope);
            if (!program.entry_scope_root.serial)
                abort();
        }
    }
    module_initialize_status_t status = direct
                                            ? initialize_module_file_direct(file,
                                                                            thread->context,
                                                                            execute_module_file,
                                                                            &execution,
                                                                            &scope,
                                                                            &failure)
                                            : initialize_module_file_observed(file,
                                                                              thread->context,
                                                                              execute_module_file,
                                                                              &execution,
                                                                              &scope,
                                                                              &failure,
                                                                              observe_module_wait);
    clear_exception(&thread->exception);
    thread->exception = failure;
    int result = finish_program_threads(proc, thread, status == MODULE_INITIALIZE_OK ? 0 : 1);
    if (program.gc_runtime
        && (!gc_participant_leave(&program.gc_main) || !gc_session_end(&program.gc_session)))
        abort();
    finish_string_cache(proc);
    if (proc->explicit_vm_exit)
        result = process_stop_code(proc);
    else if (proc->native_failed)
        result = 1;
    else if (process_stop_requested(proc))
        result = process_stop_code(proc);
    process_execution_leave(proc);
    return result;
}
