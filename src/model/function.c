/**
 * @file function.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementations of an object representing a function.
 */

#include "access.h"
#include "array.h"
#include "builtin_function.h"
#include "common_methods.h"
#include "context.h"
#include "extension_function.h"
#include "function_code.h"
#include "gc_refcount.h"
#include "lazy.h"
#include "lib/memory/allocate.h"
#include "lib/wire/wire.h"
#include "module_files.h"
#include "module_native.h"
#include "native_library.h"
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "extension_admission.h"
#include "extension_runtime.h"
#undef GOAT_NATIVE_OK
#include "native_services.h"
#include "native_trace.h"
#include "object.h"
#include "object_state.h"
#include "process.h"
#include "standard_stream.h"
#include "thread.h"
#include "transfer.h"
#include "vm/gc.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t static_to_string(const object_t *obj) {
    builtin_function_object_t *sfobj = (builtin_function_object_t *)obj;
    return (string_value_t){sfobj->descriptor->name, STRLEN(sfobj->descriptor->name), false};
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t static_to_string_notation(const object_t *obj) {
    return static_to_string(obj);
}

/** @brief Array of prototypes for the function object. */
static object_t *prototypes[1];

/** @brief Implements @ref object_vtbl_t::get_prototypes. */
static object_array_t get_prototypes(const object_t *obj) {
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        prototypes[0] = get_function_proto();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = prototypes, .size = 1};
    return result;
}

/** @brief Implements @ref object_vtbl_t::get_topology. */
static object_array_t get_topology(const object_t *obj) {
    static object_t *topology[2] = {0};
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        topology[0] = get_function_proto();
        topology[1] = get_root_object();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = topology, .size = 2};
    return result;
}

/** @brief Invokes a builtin; failed calls leave an owned pending exception. */
static bool static_call(object_t *obj, uint16_t arg_count, object_t *receiver, thread_t *thread) {
    if (!object_belongs_to_process(thread->process, obj)
        || (receiver && !object_belongs_to_process(thread->process, receiver))) {
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_invalid_argument();
        return false;
    }

    require_object_stack_size(thread->data_stack, arg_count);
    const builtin_function_t *descriptor = ((builtin_function_object_t *)obj)->descriptor;
    object_t *failure = receiver ? module_scope_failure(receiver) : NULL;
    if (failure) {
        clear_exception(&thread->exception);
        thread->exception = retain_exception(module_file_exception(module_scope_file(receiver)));
        return false;
    }
    object_t **args = arg_count ? ALLOC(arg_count * sizeof(*args)) : NULL;
    for (size_t i = 0; i < arg_count; i++)
        args[i] = pop_object_from_stack(thread->data_stack);
    for (size_t i = 0; i < arg_count / 2; i++) {
        object_t *tmp = args[i];
        args[i] = args[arg_count - 1 - i];
        args[arg_count - 1 - i] = tmp;
    }
    /* Reviewed builtin I/O may release the model lock after static_call popped
       all actual arguments, including extras. Keep independent tracing owners. */
    gc_root_scope_t roots = {0};
    if (thread->gc_call_participant
        && !enter_gc_root_scope(&roots, thread->process, args, arg_count))
        abort();
    bool saved_callback = thread->callback_ready;
    thread->callback_ready = descriptor->reviewed_callback && thread->gc_call_participant;
    operation_result_t result;
    if (arg_count < descriptor->min_args) {
        result = operation_exception(get_exception_invalid_argument());
    } else if (receiver && descriptor->execute_method) {
        result = descriptor->execute_method(receiver, args, arg_count, thread);
    } else {
        result = descriptor->execute(args, arg_count, thread);
    }
    thread->callback_ready = saved_callback;
    /* A builtin may forward the current exception's borrowed trace. Retain it before
       releasing any existing owner, including the pending exception below. */
    const exception_trace_t *trace =
        result.is_exception ? retain_exception_trace(result.trace) : NULL;
    leave_gc_root_scope(&roots);
    for (size_t i = 0; i < arg_count; i++)
        DECREF(args[i]);
    FREE(args);
    if (thread->process->explicit_vm_exit) {
        // A validated exit wins over any late result or language exception.
        release_exception_trace(trace);
        DECREFIF(result.value);
        return false;
    }
    if (result.is_exception) {
        clear_exception(&thread->exception);
        thread->exception = (exception_t){result.value, trace};
        return false;
    }
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

/** @brief Virtual table defining the behavior of the static functional object. */
static object_vtbl_t static_vtbl = {.type = TYPE_OTHER,
                                    .inc_ref = stub_memory_function,
                                    .dec_ref = stub_memory_function,
                                    .sweep = no_sweep,
                                    .release = stub_memory_function,
                                    .compare = compare_object_addresses,
                                    .clone = clone_singleton,
                                    .to_string = static_to_string,
                                    .to_string_notation = static_to_string_notation,
                                    .get_prototypes = get_prototypes,
                                    .get_topology = get_topology,
                                    .get_keys = no_object_keys,
                                    .get_property = no_object_property,
                                    .create_property = create_property_on_immutable,
                                    .set_property = set_property_on_immutable,
                                    .get_index = common_get_index,
                                    .set_index = common_set_index,
                                    .bitwise_not = stub_unary_operation,
                                    .bitwise_and = stub_bitwise,
                                    .bitwise_or = stub_bitwise,
                                    .bitwise_xor = stub_bitwise,
                                    .shift_left = stub_bitwise,
                                    .shift_right = stub_bitwise,
                                    .unary_plus = stub_unary_operation,
                                    .unary_minus = stub_unary_operation,
                                    .increment = stub_unary_operation,
                                    .decrement = stub_unary_operation,
                                    .add = stub_add,
                                    .subtract = stub_subtract,
                                    .multiply = stub_multiply,
                                    .divide = stub_divide,
                                    .modulo = stub_modulo,
                                    .power = stub_power,
                                    .less = common_less,
                                    .less_or_equal = common_less_or_equal,
                                    .greater = common_greater,
                                    .greater_or_equal = common_greater_or_equal,
                                    .equal = common_equal,
                                    .not_equal = common_not_equal,
                                    .get_boolean_value = stub_get_boolean_value,
                                    .get_integer_value = stub_get_integer_value,
                                    .get_real_value = stub_get_real_value,
                                    .call = static_call};

object_t *get_builtin_function_object(builtin_function_object_t *storage,
                                      const builtin_function_t *descriptor) {
    if (claim_static_publication(&storage->publication)) {
        storage->base.vtbl = &static_vtbl;
        storage->descriptor = descriptor;
        finish_static_publication(&storage->publication);
    }
    return &storage->base;
}

/** @brief Function body address, argument names, and captured context. */
typedef struct {
    /** @brief The base object that provides common functionality. */
    object_t base;

    /** @brief Reference count used for garbage collection. */
    gc_refcount_t refs;

    /** @brief The state of the object (unmarked, marked, zombie, or dying). */
    object_state_t state;
    object_t *gc_next; /**< Transient link for marking or last-owner release. */

    /** @brief Array of argument name objects. */
    object_t **arg_names;

    /** @brief The number of arguments the function accepts. */
    size_t arg_count;

    /** @brief The starting instruction ID for this function. */
    instr_index_t first_instr_id;
    /** @brief Explicit module-local code identity, independent of body address. */
    uint32_t function_id;
    uint64_t
        image_identity; /**< Nonreused immutable allocation identity, never a parent pointer. */
    /** @brief Positive evidence from this function body's validated FUNC instruction. */
    bool parent_independent;
    bytecode_t *interactive_origin; /**< Owned exact REPL image lease, not a GC edge. */

    /** @brief The lexical closure environment of the function. */
    object_t *closure;
    lazy_binding_t *lazy; /**< Only internal, non-callable initializer closures have state. */
    /** @brief Declaring module, domain identities and stable explicit field captures. */
    function_access_t access;

    /**
     * @brief The function was created in a context where scalar specialization was disabled.
     *
     * Functions created inside a method body resolve names through the receiver via their
     * closure, so a native specialization would bypass that resolution. The flag survives the
     * closure escaping to an outer scope.
     */
    bool native_disabled;

    /** @brief Keeps specialization metadata and library code alive. */
    native_function_descriptor_t *native_function;
} object_dynamic_function_t;

/** @brief Releases or clears a dynamic function object. */
static void clear(object_dynamic_function_t *dfobj, bool deep_cleaning) {
    remove_object_from_list(&dfobj->base.process->objects, &dfobj->base);
    if (deep_cleaning) {
        for (size_t index = 0; index < dfobj->arg_count; index++) {
            DECREF(dfobj->arg_names[index]);
        }
        DECREFIF(dfobj->closure);
        if (dfobj->lazy) {
            DECREFIF(dfobj->lazy->arguments);
            DECREFIF(dfobj->lazy->receiver);
            DECREFIF(dfobj->lazy->result.value);
        }
    }
    if (dfobj->lazy) {
        release_exception_trace(dfobj->lazy->result.trace);
        FREE(dfobj->lazy);
    }
    release_native_function_descriptor(dfobj->native_function);
    free_bytecode(dfobj->interactive_origin);
    if (dfobj->closure)
        clear_function_access(&dfobj->access, deep_cleaning);
    FREE(dfobj->arg_names);
    FREE(dfobj);
}

/** @brief Implements @ref object_vtbl_t::inc_ref. */
static void inc_ref(object_t *obj) {
    object_dynamic_function_t *dfobj = (object_dynamic_function_t *)obj;
    retain_gc_ref(&dfobj->refs);
}

/** @brief Implements @ref object_vtbl_t::dec_ref. */
static void dec_ref(object_t *obj) {
    object_dynamic_function_t *dfobj = (object_dynamic_function_t *)obj;
    if (dfobj->state == DYING || !release_gc_ref(&dfobj->refs))
        return;
    dfobj->state = DYING;
    enqueue_last_ref_release(obj);
}

/** @brief Drops immediate function ownership and disposes of its descriptors. */
static void finalize_last_ref(object_t *obj) {
    object_dynamic_function_t *function = (object_dynamic_function_t *)obj;
    assert(function->state == DYING && !function->refs);
    clear(function, true);
}

/** @brief Marks once, placing immediate children on the collector's later worklist. */
static void mark(object_t *obj, object_t **pending) {
    object_dynamic_function_t *function = (object_dynamic_function_t *)obj;
    if (function->state != UNMARKED)
        return;
    assert(!function->gc_next);
    function->state = MARKED;
    function->gc_next = *pending;
    *pending = obj;
}

/** @brief Accesses a queued object's worklist link. */
static object_t **gc_link(object_t *obj) {
    return &((object_dynamic_function_t *)obj)->gc_next;
}

/** @brief Lists immediate tracing edges and records weak self edges separately. */
static void visit_edges(object_t *obj, gc_edge_visitor_t visit, void *data) {
    object_dynamic_function_t *function = (object_dynamic_function_t *)obj;
    if (function->closure) {
        visit(function->closure, true, data);
        visit_function_access_gc_edges(&function->access, visit, data);
    }
    if (function->lazy) {
        if (function->lazy->arguments)
            visit(function->lazy->arguments, true, data);
        if (function->lazy->receiver)
            visit(function->lazy->receiver, true, data);
        if (function->lazy->result.value)
            visit(function->lazy->result.value, true, data);
    }
    for (size_t i = 0; i < function->arg_count; ++i)
        visit(function->arg_names[i], true, data);
}

/** @brief Subtracts a swept edge while a traced owner keeps the value alive. */
static void drop_marked_reference(object_t *obj) {
    object_dynamic_function_t *function = (object_dynamic_function_t *)obj;
    if (function->state == MARKED)
        drop_swept_gc_ref(&function->refs);
}

/** @brief Reconciles each owned edge of a dead object once. */
static void reconcile_edges(object_t *obj) {
    if (((object_dynamic_function_t *)obj)->state == UNMARKED)
        visit_edges(obj, drop_owned_swept_edge, obj->process);
}

/** @brief Implements @ref object_vtbl_t::sweep. */
static bool sweep(object_t *obj) {
    object_dynamic_function_t *dfobj = (object_dynamic_function_t *)obj;
    if (dfobj->state == UNMARKED) {
        clear(dfobj, false);
        return true;
    } else {
        dfobj->state = UNMARKED;
        return false;
    }
}

/** @brief Implements @ref object_vtbl_t::release. */
static void release(object_t *obj) {
    object_dynamic_function_t *dfobj = (object_dynamic_function_t *)obj;
    clear(dfobj, false);
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t dynamic_to_string(const object_t *obj) {
    return get_lazy_binding(obj) ? STATIC_STRING(U"<lazy>") : STATIC_STRING(U"func");
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t dynamic_to_string_notation(const object_t *obj) {
    return dynamic_to_string(obj);
}

/** @brief Classifies actual values without coercion or user-visible conversion. */
static uint32_t native_argument_type(const object_t *argument) {
    return is_integer_object(argument)            ? GOAT_NATIVE_I64
           : is_real_object(argument)             ? GOAT_NATIVE_F64
           : argument->vtbl->type == TYPE_BOOLEAN ? GOAT_NATIVE_BOOL
           : is_character_object(argument)        ? GOAT_NATIVE_CHAR
           : argument->vtbl->type == TYPE_STRING  ? GOAT_NATIVE_STRING
           : argument == get_null_object()        ? GOAT_NATIVE_NULL
                                                  : GOAT_NATIVE_INVALID;
}

/** @brief Selects a unique applicable formal-parameter signature without consuming arguments. */
static const goat_native_entry_v2_t *select_native_entry(const object_dynamic_function_t *function,
                                                         uint16_t count,
                                                         object_stack_t *stack) {
    if (count < function->arg_count)
        return NULL;
    /* Extras are part of the native call payload too. Reject unsupported objects before
       entering any adapter, without invoking conversion methods or consuming values. */
    for (uint32_t i = 0; i < count; i++) {
        if (native_argument_type(peek_object_from_stack(stack, count - 1 - i))
            == GOAT_NATIVE_INVALID)
            return NULL;
    }
    const goat_native_entry_v2_t *selected = NULL;
    for (uint32_t i = 0; i < get_native_function_entry_count(function->native_function); i++) {
        const goat_native_entry_v2_t *entry =
            get_native_function_entry(function->native_function, i);
        if (entry->parameter_count != function->arg_count)
            continue;
        size_t j = 0;
        for (; j < function->arg_count; j++) {
            object_t *arg = peek_object_from_stack(stack, count - 1 - j);
            uint32_t type = native_argument_type(arg);
            if (!goat_native_contract_accepts(entry->parameter_types[j], type))
                break;
        }
        if (j == function->arg_count) {
            /* Nullable contracts can intersect at null or a concrete slot.
               Never make the observable dispatch depend on table order. */
            if (selected)
                return NULL;
            selected = entry;
        }
    }
    return selected;
}

/** @brief VM-owned optional service; memory-only native hosts remain independent. */
static uint32_t GOAT_NATIVE_CALL native_request_exit(void *state,
                                                     uint32_t count,
                                                     uint32_t type,
                                                     int64_t code) {
    native_memory_t *memory = state;
    if (native_vm_stopping(memory->call))
        return GOAT_NATIVE_STOPPED;
    if (memory->call->output.failed)
        return GOAT_NATIVE_HOST_EXCEPTION;
    submit_exit_request(&memory->call->exit_request, count == 1 && type == GOAT_NATIVE_I64, code);
    return GOAT_NATIVE_HOST_EXCEPTION;
}

/** @brief Commits one native result; backend failures never execute the body a second time. */
static bool invoke_native_entry(const goat_native_entry_v2_t *entry,
                                uint16_t count,
                                thread_t *thread,
                                native_invocation_t *call) {
    goat_native_value_v2_t *args = count ? CALLOC(count * sizeof(*args)) : NULL;
    native_memory_t memory = {.call = call, .exit_callback = native_request_exit};
    goat_native_context_v2_t native_context = init_native_context(&memory);
    for (uint32_t i = 0; i < count; i++) {
        object_t *arg = peek_object_from_stack(thread->data_stack, count - 1 - i);
        args[i].type = native_argument_type(arg);
        if (args[i].type == GOAT_NATIVE_I64)
            args[i].value.integer = get_object_integer_value(arg).value;
        else if (args[i].type == GOAT_NATIVE_F64)
            args[i].value.real = get_object_real_value(arg).value;
        else if (args[i].type == GOAT_NATIVE_BOOL)
            args[i].value.boolean = get_object_boolean_value(arg) ? 1 : 0;
        else if (args[i].type == GOAT_NATIVE_CHAR)
            args[i].value.character = (uint32_t)get_object_integer_value(arg).value;
        else if (args[i].type == GOAT_NATIVE_STRING) {
            string_value_t string = convert_object_to_string(arg);
            goat_native_string_view_v2_t *view =
                goat_native_allocate(&native_context, sizeof(*view));
            /* String objects supply borrowed storage; keep the VM arguments alive. */
            *view = (goat_native_string_view_v2_t){string.data, string.length};
            args[i].value.string = view;
        }
    }
    goat_native_value_v2_t result = {0};
    call->vm_stop = &thread->process->stop_status;
    bind_native_output(thread->process, &call->output);
    thread->native_attempts++;
    gc_participant_t *wait = gc_call_wait_begin(thread);
    bool foreign = !(entry->flags & GOAT_NATIVE_POLL_STOP);
    if (foreign)
        enter_process_foreign_activation(thread->process);
    size_t execution_depth = process_execution_suspend(thread->process);
    uint32_t status = entry->invoke(&native_context, GOAT_NATIVE_ABI_VERSION, count, args, &result);
    process_execution_resume(thread->process, execution_depth);
    if (foreign)
        leave_process_foreign_activation(thread->process);
    gc_call_wait_end(wait);
    FREE(args);
    if (call->exit_request.accepted)
        commit_native_vm_exit(thread->process, call->exit_request.code);
    /* The parked activation owned its context until return. A late status
       cannot replace the accepted stop, copy its result, or replay Goat. */
    if (native_vm_stopping(call)) {
        thread->process->native_terminal_stop = true;
        goat_native_deallocate_all(&native_context);
        return false;
    }
    if (native_service_failed(call) && status == GOAT_NATIVE_HOST_EXCEPTION) {
        publish_native_service_error(thread, call);
        thread->native_status = GOAT_NATIVE_OK;
        goat_native_deallocate_all(&native_context);
        return false;
    }
    if (!native_service_failed(call) && status == GOAT_NATIVE_DIVISION_BY_ZERO) {
        /* Publish only after the host has restored execution and GC participation. */
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_division_by_zero();
        thread->native_status = GOAT_NATIVE_OK;
        goat_native_deallocate_all(&native_context);
        return false;
    }
    if (native_service_failed(call))
        status = GOAT_NATIVE_BAD_REQUEST;
    /* Failure leaves the output unspecified. Never inspect it unless the call succeeded. */
    if (status == GOAT_NATIVE_OK
        && (!goat_native_contract_accepts(entry->return_type, result.type)
            || !goat_native_value_valid(&result)))
        status = GOAT_NATIVE_BAD_REQUEST;
    thread->native_status = status;
    if (status != GOAT_NATIVE_OK) {
        goat_native_deallocate_all(&native_context);
        return false;
    }
    thread->native_successes++;
    object_t *value;
    if (result.type == GOAT_NATIVE_NULL)
        value = get_null_object();
    else if (result.type == GOAT_NATIVE_I64)
        value = create_integer_object(thread->process, result.value.integer);
    else if (result.type == GOAT_NATIVE_F64)
        value = create_real_number_object(thread->process, result.value.real);
    else if (result.type == GOAT_NATIVE_BOOL)
        value = get_boolean_object(result.value.boolean != 0);
    else if (result.type == GOAT_NATIVE_CHAR)
        value = create_character_object(thread->process, result.value.character);
    else {
        /* Copy borrowed payload before clearing context or releasing aliased VM arguments. */
        value = create_string_object(
            thread->process,
            (string_value_t){result.value.string->data, result.value.string->length, false});
    }
    goat_native_deallocate_all(&native_context);
    for (uint16_t i = 0; i < count; i++) {
        object_t *arg = pop_object_from_stack(thread->data_stack);
        DECREF(arg);
    }
    push_object_onto_stack(thread->data_stack, value);
    thread->instr_id++;
    return true;
}

/** @brief Reads only a descriptor wholly contained in the immutable bytecode image. */
static const data_descriptor_t *
receiver_proof_data(const bytecode_t *code, uint32_t id, uint32_t kind, size_t item_size) {
    if (id >= code->data_descriptor_count)
        return NULL;
    uintptr_t base = (uintptr_t)code->buffer, data = (uintptr_t)code->data;
    if (data < base || data - base > code->buffer_size)
        return NULL;
    size_t available = code->buffer_size - (size_t)(data - base);
    const data_descriptor_t *descriptor = code->data_descriptors + id;
    if (descriptor->kind != kind || descriptor->offset > available
        || descriptor->size > available - descriptor->offset
        || descriptor->count > descriptor->size / item_size)
        return NULL;
    return descriptor;
}

/** @brief Proves a bounded module body does not observe the changed member this.
 * Only used when receiver equals closure, so bare name lookup remains identical.
 * arguments, lexical writes and ordinary calls do not expose this. Reject explicit
 * this, aliased object writes, scope-object escapes and closures capturing the frame.
 * Scan every instruction, including code beyond a return reached on another branch.
 * This is not an adapter purity claim: external adapters may intentionally have effects.
 */
static bool module_body_ignores_receiver(module_files_t *module,
                                         const object_dynamic_function_t *function) {
    const bytecode_t *code = module ? module_files_bytecode(module) : NULL;
    if (!code)
        return false;
    const bytecode_function_t *entry = NULL;
    for (size_t i = 0; i < code->function_count; ++i)
        if (code->functions[i].id == function->function_id
            && code->functions[i].body == function->first_instr_id
            && code->functions[i].file == function->access.file_id)
            entry = code->functions + i;
    if (!entry || entry->parameter_count != function->arg_count || entry->file >= code->file_count
        || entry->body >= code->instructions_count)
        return false;
    const bytecode_file_t *file = code->files + entry->file;
    if (file->first > code->instructions_count
        || file->count > code->instructions_count - file->first || entry->body < file->first
        || entry->body - file->first >= file->count)
        return false;
    size_t end = (size_t)file->first + file->count;
    for (size_t i = 0; i < code->function_count; ++i)
        if (code->functions[i].body > entry->body && code->functions[i].body < end)
            end = code->functions[i].body;
    bool has_return = false;
    for (size_t pc = entry->body; pc < end; ++pc) {
        instruction_t instruction = code->instructions[pc];
        switch (instruction.opcode) {
            case RET:
                has_return = true;
                break;
            case JUMP:
            case JIF:
            case LAND:
            case LOR:
                if (instruction.arg1 < entry->body || instruction.arg1 >= end)
                    return false;
                break;
            case VLOAD:
            case STORE:
            case CHECKVAR:
            case BLOAD:
            case BSTORE:
            case CHECKBOUND: {
                uint32_t name_id = instruction.arg1;
                if (instruction.opcode == BLOAD || instruction.opcode == BSTORE
                    || instruction.opcode == CHECKBOUND) {
                    const data_descriptor_t *declaration =
                        receiver_proof_data(code, name_id, DATA_DECLARATION, sizeof(uint32_t));
                    if (!declaration || declaration->size < sizeof(declaration_descriptor_t))
                        return false;
                    name_id = read_le32(code->data + declaration->offset + 4);
                }
                const data_descriptor_t *name =
                    receiver_proof_data(code, name_id, DATA_STRING, sizeof(gchar_t));
                if (!name)
                    return false;
                const gchar_t *text = (const gchar_t *)(code->data + name->offset);
                if (name->count == 4 && !MEMCMP(text, U"this", 4))
                    return false;
                break;
            }
            case GETPROP:
            case GETINDEX:
            case CALL:
            case BOOL:
            case NOP:
            case ARG:
            case POP:
            case DUP:
            case DUPN:
            case ROTATE:
            case NIL:
            case TRUE:
            case FALSE:
            case ILOAD32:
            case ILOAD64:
            case RLOAD:
            case SLOAD:
            case CLOAD:
            case UPLUS:
            case UMINUS:
            case INC:
            case DEC:
            case LNOT:
            case BNOT:
            case BAND:
            case BOR:
            case BXOR:
            case SHL:
            case SHR:
            case ADD:
            case SUB:
            case MUL:
            case DIVIDE:
            case MODULO:
            case POWER:
            case LESS:
            case LEQ:
            case GREATER:
            case GREQ:
            case EQUAL:
            case DIFF:
                break;
            default:
                return false;
        }
    }
    return has_return;
}

static const exception_trace_t *source_trace(thread_t *thread,
                                             const object_dynamic_function_t *function,
                                             module_files_t *files,
                                             const native_frames_t *frames) {
    native_trace_entry_t outer = {function->access.module,
                                  function->access.file_id,
                                  function->first_instr_id};
    const bytecode_t *code =
        files ? module_files_bytecode(files) : vm_entry_bytecode(thread->process, outer.module);
    return resolve_native_trace(thread->context, outer, code, frames);
}

/** @brief Chooses native execution before allocating a bytecode call context. */
static bool dynamic_call_impl(object_t *obj,
                              uint16_t arg_count,
                              object_t *receiver,
                              thread_t *thread,
                              bool operator_receiver) {
    if (!object_belongs_to_process(thread->process, obj)
        || (receiver && !object_belongs_to_process(thread->process, receiver))) {
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_invalid_argument();
        return false;
    }

    if (thread->process->native_failed)
        return false;
    require_object_stack_size(thread->data_stack, arg_count);
    object_dynamic_function_t *dfobj = (object_dynamic_function_t *)obj;
    if (dfobj->lazy) {
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_invalid_operation();
        return false;
    }
    object_t *failure =
        module_files_failure(thread->process, dfobj->access.module, dfobj->access.file_id);
    if (failure) {
        clear_exception(&thread->exception);
        thread->exception = retain_exception(
            module_files_exception(thread->process, dfobj->access.module, dfobj->access.file_id));
        return false;
    }
    module_files_t *module = find_module_files(thread->process, dfobj->access.module);
    bool module_native = module_files_native(module) != NULL;
    bool retry = false;
    if (!operator_receiver
        && (!receiver
            || (receiver == dfobj->closure && module_body_ignores_receiver(module, dfobj)))
        && !thread->context->native_disabled && !dfobj->native_disabled) {
        module_native_call_status_t status = call_module_native(module,
                                                                dfobj->access.file_id,
                                                                dfobj->function_id,
                                                                dfobj->first_instr_id,
                                                                dfobj->arg_count,
                                                                arg_count,
                                                                thread);
        if (status == MODULE_NATIVE_RETRY)
            retry = true;
        else if (status != MODULE_NATIVE_FALLBACK)
            return status == MODULE_NATIVE_COMPLETE;
    }
    /* Scalar specializations do not model receiver-aware lookup. Exclude methods and their
       captured closures from that fast path. */
    const goat_native_entry_v2_t *entry =
        operator_receiver || module_native || receiver || thread->context->native_disabled
                || dfobj->native_disabled
            ? NULL
            : select_native_entry(dfobj, arg_count, thread->data_stack);
    if (entry && thread->process->native_poll_required && !(entry->flags & GOAT_NATIVE_POLL_STOP))
        entry = NULL;
    if (entry) {
        native_invocation_t call = {
            .exit_request = {.initializing = thread->initialization_depth != 0,
                             .vm_local = thread->process->native_vm_exit}};
        if (!native_stack_has_headroom()) {
            retry = true;
        } else if (invoke_native_entry(entry, arg_count, thread, &call)) {
            return true;
        } else if (native_stop_observed(&call)) {
            return false;
        } else if (!thread->native_status && thread->exception.value) {
            if (!thread->exception.trace)
                thread->exception.trace = source_trace(thread, dfobj, module, &call.frames);
            return false;
        } else if (thread->native_status == GOAT_NATIVE_RESOURCE_LIMIT
                   && (entry->flags & GOAT_NATIVE_PURE) && native_replay_allowed(&call)) {
            retry = true;
        } else {
            /* Native adapters do not allocate a VM call frame. Preserve the callee's
             * module/file and body location alongside the caller chain before reporting
             * this terminal backend failure. It remains a backend error, not a catchable
             * Goat exception, and must never cause a second execution of the body. */
            clear_exception(&thread->exception);
            thread->exception.trace = source_trace(thread, dfobj, module, &call.frames);
            return false;
        }
    }
    if (retry) {
        thread->native_retries++;
        thread->native_status = GOAT_NATIVE_OK;
    }
    object_t *method_protos[2] = {dfobj->closure, receiver};
    context_t *ctx = create_context_with_protos_in_file(
        thread->process,
        thread->context,
        receiver ? (object_array_t){method_protos, 2} : (object_array_t){&dfobj->closure, 1},
        dfobj->access.module,
        dfobj->access.file_id);
    inherit_function_access(&ctx->access, &dfobj->access);
    add_inherited_receiver_access(&ctx->access, receiver, &dfobj->access);
    create_object_property(ctx->data, get_this_key(), ctx->data, true);
    if (receiver) {
        ctx->call_receiver = receiver;
        INCREF(receiver);
    }
    /* Receiver-sensitive closures cannot use scalar specialization. Independently resolved
       helpers may still use native code; only a resource-retry barrier disables descendants. */
    ctx->native_disabled = ctx->native_disabled || retry;
    ctx->native_receiver_scope = receiver || dfobj->native_disabled;
    ctx->control_flow = FLOW_RETURN;
    ctx->jump_address[0] = thread->instr_id + 1;
    uint16_t index;
    object_t **popped = arg_count ? ALLOC(arg_count * sizeof(*popped)) : NULL;
    for (size_t i = 0; i < arg_count; i++)
        popped[arg_count - 1 - i] = pop_object_from_stack(thread->data_stack);
    /* Snapshot every actual value before parameters can change or extras are released. */
    capture_context_arguments(ctx, (object_array_t){popped, arg_count});
    for (index = 0; index < arg_count && index < dfobj->arg_count; index++) {
        object_t *arg = popped[index];
        create_object_property(ctx->data, dfobj->arg_names[index], arg, false);
        DECREF(arg);
    }
    for (; index < dfobj->arg_count; index++) {
        create_object_property(ctx->data, dfobj->arg_names[index], get_null_object(), false);
    }
    /* Extra actual arguments have been evaluated but have no parameter binding. */
    for (size_t extra = dfobj->arg_count; extra < arg_count; extra++) {
        object_t *arg = popped[extra];
        DECREF(arg);
    }
    FREE(popped);
    stack_index_t ret_value_index = push_object_onto_stack(thread->data_stack, get_null_object());
    ctx->ret_value_index = ret_value_index;
    ctx->unwinding_index = ret_value_index;
    thread->context = ctx;
    thread->instr_id = dfobj->first_instr_id;
    return true;
}

/** @brief Member calls bind this to the receiver; plain calls keep scope-local this. */
static bool dynamic_call(object_t *obj, uint16_t count, object_t *receiver, thread_t *thread) {
    return dynamic_call_impl(obj, count, receiver, thread, false);
}

/** @brief Virtual table defining the behavior of the dynamic functional object. */
static size_t gc_payload_of_vector(const vector_t *vector) {
    return sizeof(*vector) + allocation_payload_size(vector->data);
}

/** @brief Direct dynamically owned payload in this part of the managed heap. */
static size_t gc_owned_payload(const object_t *obj) {
    const object_dynamic_function_t *function = (const object_dynamic_function_t *)obj;
    size_t bytes = sizeof(*function) + allocation_payload_size(function->arg_names)
                   + allocation_payload_size(function->lazy);
    if (!function->closure)
        return bytes;
    const function_access_t *access = &function->access;
    return bytes + gc_payload_of_vector(access->domains)
           + gc_payload_of_vector(access->protected_domains)
           + gc_payload_of_vector(access->captures) + gc_payload_of_vector(access->lexical_scopes)
           + access->captures->size * sizeof(field_capture_t);
}

/** An extension binding has no bytecode address, closure or scalar native
 * descriptor. Keep it out of the dynamic function layout entirely. */
typedef struct {
    object_t base;
    gc_refcount_t refs;
    object_state_t state;
    object_t *gc_next;
    function_access_t access;             /**< Exact declaring identity, no captured grants. */
    extension_function_binding_t binding; /**< Borrowed from the live verified graph. */
} object_extension_function_t;

static object_vtbl_t extension_vtbl;

const extension_function_binding_t *get_extension_function_binding(const object_t *function) {
    return function && function->vtbl == &extension_vtbl
               ? &((const object_extension_function_t *)function)->binding
               : NULL;
}

static void clear_extension(object_extension_function_t *function, bool deep) {
    remove_object_from_list(&function->base.process->objects, &function->base);
    clear_function_access(&function->access, deep);
    FREE(function);
}

static void extension_inc_ref(object_t *object) {
    retain_gc_ref(&((object_extension_function_t *)object)->refs);
}

static void extension_dec_ref(object_t *object) {
    object_extension_function_t *function = (object_extension_function_t *)object;
    if (function->state == DYING || !release_gc_ref(&function->refs))
        return;
    function->state = DYING;
    enqueue_last_ref_release(object);
}

static void extension_finalize(object_t *object) {
    object_extension_function_t *function = (object_extension_function_t *)object;
    assert(function->state == DYING && !function->refs);
    clear_extension(function, true);
}

static void extension_release(object_t *object) {
    clear_extension((object_extension_function_t *)object, false);
}

static void extension_mark(object_t *object, object_t **pending) {
    object_extension_function_t *function = (object_extension_function_t *)object;
    if (function->state != UNMARKED)
        return;
    assert(!function->gc_next);
    function->state = MARKED;
    function->gc_next = *pending;
    *pending = object;
}

static object_t **extension_gc_link(object_t *object) {
    return &((object_extension_function_t *)object)->gc_next;
}

static void extension_visit(object_t *object, gc_edge_visitor_t visit, void *data) {
    visit_function_access_gc_edges(&((object_extension_function_t *)object)->access, visit, data);
}

static void extension_drop_swept_reference(object_t *object) {
    object_extension_function_t *function = (object_extension_function_t *)object;
    if (function->state == MARKED)
        drop_swept_gc_ref(&function->refs);
}

static void extension_reconcile(object_t *object) {
    if (((object_extension_function_t *)object)->state == UNMARKED)
        extension_visit(object, drop_owned_swept_edge, object->process);
}

static bool extension_sweep(object_t *object) {
    object_extension_function_t *function = (object_extension_function_t *)object;
    if (function->state == UNMARKED) {
        clear_extension(function, false);
        return true;
    }
    function->state = UNMARKED;
    return false;
}

static size_t extension_payload(const object_t *object) {
    const function_access_t *access = &((const object_extension_function_t *)object)->access;
    return sizeof(object_extension_function_t) + gc_payload_of_vector(access->domains)
           + gc_payload_of_vector(access->protected_domains)
           + gc_payload_of_vector(access->captures) + gc_payload_of_vector(access->lexical_scopes)
           + access->captures->size * sizeof(field_capture_t);
}

static string_value_t extension_to_string(const object_t *object) {
    return STATIC_STRING(U"func");
}

/* Recheck metadata and policy at the actual call. No code is loaded: this
 * path can only reach an explicitly installed synchronous test receiver.
 */
static bool extension_call(object_t *object, uint16_t count, object_t *receiver, thread_t *thread) {
    clear_exception(&thread->exception);
    if (!object_belongs_to_process(thread->process, object)
        || (receiver && !object_belongs_to_process(thread->process, receiver))) {
        thread->exception.value = get_exception_invalid_argument();
        return false;
    }
    if (thread->process->native_failed)
        return false;
    require_object_stack_size(thread->data_stack, count);
    const object_extension_function_t *function = (const object_extension_function_t *)object;
    if (module_files_failure(thread->process, function->access.module, function->access.file_id)) {
        thread->exception = retain_exception(module_files_exception(thread->process,
                                                                    function->access.module,
                                                                    function->access.file_id));
        return false;
    }
    // Root the callable and every argument through test-receiver completion,
    // including extras and aliases. Unlike a native frame, no pointer escapes.
    object_t **args = count ? ALLOC(count * sizeof(*args)) : NULL;
    for (size_t i = count; i > 0; --i)
        args[i - 1] = pop_object_from_stack(thread->data_stack);
    object_t *owners[] = {object, receiver ? receiver : get_null_object()};
    gc_root_scope_t call_root = {0}, arguments = {0};
    if (!enter_gc_root_scope(&call_root, thread->process, owners, 2)
        || !enter_gc_root_scope(&arguments, thread->process, args, count))
        abort();
    operation_result_t result =
        dispatch_extension_test_call(&function->binding, args, count, thread);
    if (!result.value || !object_belongs_to_process(thread->process, result.value))
        result = operation_exception(get_exception_invalid_operation());
    const exception_trace_t *trace =
        result.is_exception ? retain_exception_trace(result.trace) : NULL;
    leave_gc_root_scope(&arguments);
    for (size_t i = 0; i < count; ++i)
        DECREF(args[i]);
    FREE(args);
    leave_gc_root_scope(&call_root);
    if (thread->process->explicit_vm_exit
        || (process_has_controlled_extension_admission(thread->process)
            && process_stop_requested(thread->process))) {
        release_exception_trace(trace);
        DECREF(result.value);
        return false;
    }
    if (result.is_exception) {
        clear_exception(&thread->exception);
        thread->exception = (exception_t){result.value, trace};
        return false;
    }
    push_object_onto_stack(thread->data_stack, result.value);
    thread->instr_id++;
    return true;
}

object_t *create_extension_function_object(process_t *process,
                                           module_t *module,
                                           uint32_t file_id,
                                           const char *key,
                                           size_t length) {
    extension_function_binding_t binding;
    if (!resolve_extension_function_binding(process, module, file_id, key, length, &binding))
        return NULL;
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        // Function's ordinary value operations are identical to the static
        // vtable; all lifetime/GC methods and dispatch use our own layout.
        extension_vtbl = static_vtbl;
        extension_vtbl.inc_ref = extension_inc_ref;
        extension_vtbl.dec_ref = extension_dec_ref;
        extension_vtbl.finalize_last_ref = extension_finalize;
        extension_vtbl.gc_owned_payload = extension_payload;
        extension_vtbl.mark = extension_mark;
        extension_vtbl.gc_link = extension_gc_link;
        extension_vtbl.visit_gc_edges = extension_visit;
        extension_vtbl.sweep = extension_sweep;
        extension_vtbl.drop_swept_reference = extension_drop_swept_reference;
        extension_vtbl.reconcile_swept_edges = extension_reconcile;
        extension_vtbl.release = extension_release;
        extension_vtbl.to_string = extension_to_string;
        extension_vtbl.to_string_notation = extension_to_string;
        extension_vtbl.call = extension_call;
        finish_static_publication(&ready);
    }
    object_extension_function_t *object = CALLOC(sizeof(*object));
    object->base = (object_t){.vtbl = &extension_vtbl, .process = process};
    object->refs = 1;
    object->state = UNMARKED;
    object->binding = binding;
    init_function_access_in_file(&object->access, module, file_id);
    object->access.process = process;
    // The graph and file set survive until all this VM's objects are destroyed.
    // No caller lexical scope, receiver grant or mutable parent identity is captured.
    add_object_to_list(&process->objects, &object->base);
    return &object->base;
}

static object_vtbl_t dynamic_vtbl = {.type = TYPE_OTHER,
                                     .inc_ref = inc_ref,
                                     .dec_ref = dec_ref,
                                     .finalize_last_ref = finalize_last_ref,
                                     .gc_owned_payload = gc_owned_payload,
                                     .mark = mark,
                                     .gc_link = gc_link,
                                     .visit_gc_edges = visit_edges,
                                     .sweep = sweep,
                                     .drop_swept_reference = drop_marked_reference,
                                     .reconcile_swept_edges = reconcile_edges,
                                     .release = release,
                                     .compare = compare_object_addresses,
                                     .clone = clone_singleton,
                                     .to_string = dynamic_to_string,
                                     .to_string_notation = dynamic_to_string_notation,
                                     .get_prototypes = get_prototypes,
                                     .get_topology = get_topology,
                                     .get_keys = no_object_keys,
                                     .get_property = no_object_property,
                                     .create_property = create_property_on_immutable,
                                     .set_property = set_property_on_immutable,
                                     .get_index = common_get_index,
                                     .set_index = common_set_index,
                                     .bitwise_not = stub_unary_operation,
                                     .bitwise_and = stub_bitwise,
                                     .bitwise_or = stub_bitwise,
                                     .bitwise_xor = stub_bitwise,
                                     .shift_left = stub_bitwise,
                                     .shift_right = stub_bitwise,
                                     .unary_plus = stub_unary_operation,
                                     .unary_minus = stub_unary_operation,
                                     .increment = stub_unary_operation,
                                     .decrement = stub_unary_operation,
                                     .add = stub_add,
                                     .subtract = stub_subtract,
                                     .multiply = stub_multiply,
                                     .divide = stub_divide,
                                     .modulo = stub_modulo,
                                     .power = stub_power,
                                     .less = common_less,
                                     .less_or_equal = common_less_or_equal,
                                     .greater = common_greater,
                                     .greater_or_equal = common_greater_or_equal,
                                     .equal = common_equal,
                                     .not_equal = common_not_equal,
                                     .get_boolean_value = stub_get_boolean_value,
                                     .get_integer_value = stub_get_integer_value,
                                     .get_real_value = stub_get_real_value,
                                     .call = dynamic_call};

object_t *create_function_object(process_t *process,
                                 object_t **arg_names,
                                 size_t arg_count,
                                 instr_index_t first_instr_id,
                                 object_t *closure,
                                 native_function_descriptor_t *native_function,
                                 bool native_disabled) {
    if (!process || !object_belongs_to_process(process, closure)
        || !objects_belong_to_process(process, (object_array_t){arg_names, arg_count}))
        return NULL;
    object_dynamic_function_t *obj =
        (object_dynamic_function_t *)CALLOC(sizeof(object_dynamic_function_t));
    obj->base.vtbl = &dynamic_vtbl;
    obj->base.process = process;
    obj->refs = 1;
    obj->state = UNMARKED;
    obj->arg_names = arg_names;
    obj->arg_count = arg_count;
    for (size_t index = 0; index < arg_count; index++) {
        INCREF(arg_names[index]);
    }
    obj->first_instr_id = first_instr_id;
    obj->native_function = retain_native_function_descriptor(native_function);
    obj->closure = closure;
    init_function_access_in_file(&obj->access,
                                 get_object_module(closure),
                                 get_object_file_id(closure));
    obj->access.process = process;
    access_domain_t *domain = get_object_access_domain(closure);
    if (domain)
        add_function_access_domain(&obj->access, domain);
    add_lexical_scope(&obj->access, closure);
    INCREF(closure);
    obj->native_disabled = native_disabled;
    add_object_to_list(&process->objects, &obj->base);
    return &obj->base;
}

object_t *create_lazy_binding(thread_t *thread, instr_index_t entry) {
    context_t *scope = thread->context;
    object_t *object =
        create_function_object(thread->process, NULL, 0, entry, scope->data, NULL, true);
    object_dynamic_function_t *function = (object_dynamic_function_t *)object;
    inherit_function_access(&function->access, &scope->access);
    lazy_binding_t *binding = function->lazy = CALLOC(sizeof(*binding));
    binding->receiver = scope->call_receiver;
    binding->arguments = get_context_arguments(scope);
    if (binding->receiver)
        INCREF(binding->receiver);
    if (binding->arguments)
        INCREF(binding->arguments);
    return object;
}

lazy_binding_t *get_lazy_binding(const object_t *object) {
    return object && object->vtbl == &dynamic_vtbl
               ? ((const object_dynamic_function_t *)object)->lazy
               : NULL;
}

object_t *published_value(object_t *object) {
    lazy_binding_t *binding = get_lazy_binding(object);
    return binding && !binding->failed && binding->result.value ? binding->result.value : object;
}

void enter_lazy_initializer(thread_t *thread, object_t *object) {
    object_dynamic_function_t *function = (object_dynamic_function_t *)object;
    lazy_binding_t *binding = function->lazy;
    assert(binding && !binding->owner && !binding->result.value);
    binding->owner = thread;
    /* Only the evaluating frame needs the captured environment. Once a result
     * is published it must not keep an otherwise dead factory invocation alive. */
    context_t *frame =
        adopt_initializer_context(thread->context, function->closure, function->access);
    function->closure = NULL;
    function->access = (function_access_t){0};
    /* No implicit this or new arguments array. The expression sees its declaring call. */
    frame->call_receiver = binding->receiver;
    frame->arguments = binding->arguments;
    binding->receiver = binding->arguments = NULL;
    frame->native_receiver_scope = true;
    frame->control_flow = FLOW_RETURN;
    frame->jump_address[0] = thread->instr_id + 1;
    frame->ret_value_index = push_object_onto_stack(thread->data_stack, object);
    frame->unwinding_index = frame->ret_value_index;
    thread->context = frame;
    thread->instr_id = function->first_instr_id;
}

void finish_lazy_initializer(thread_t *thread, context_t *frame, exception_t outcome, bool failed) {
    object_t *object = thread->data_stack->objects[frame->ret_value_index];
    lazy_binding_t *binding = get_lazy_binding(object);
    assert(binding && binding->owner == thread && outcome.value);
    binding->result = retain_exception(outcome);
    binding->failed = failed;
    binding->owner = NULL;
    if (broadcast_os_condition(thread->process->threads_changed) != OS_THREAD_OK)
        abort();
}

void set_function_code_identity(object_t *function,
                                uint64_t image_identity,
                                uint32_t function_id,
                                bool parent_independent) {
    if (function && function->vtbl == &dynamic_vtbl) {
        object_dynamic_function_t *dynamic = (object_dynamic_function_t *)function;
        if (dynamic->interactive_origin
            && (dynamic->image_identity != image_identity || dynamic->function_id != function_id
                || !parent_independent)) {
            free_bytecode(dynamic->interactive_origin);
            dynamic->interactive_origin = NULL;
        }
        dynamic->image_identity = image_identity;
        dynamic->function_id = function_id;
        dynamic->parent_independent = image_identity && function_id && parent_independent;
    }
}

bool object_function_has_parent_independence(const object_t *function) {
    if (!function || function->vtbl != &dynamic_vtbl)
        return false;
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    return !dynamic->lazy && dynamic->image_identity && dynamic->function_id
           && dynamic->parent_independent;
}

object_array_t get_function_parameter_names(const object_t *function) {
    if (!function || function->vtbl != &dynamic_vtbl)
        return (object_array_t){0};
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    return (object_array_t){dynamic->arg_names, dynamic->arg_count};
}

object_t *function_code_closure(const object_t *function) {
    return function && function->vtbl == &dynamic_vtbl
               ? ((const object_dynamic_function_t *)function)->closure
               : NULL;
}

bool function_code_native_disabled(const object_t *function) {
    return !function || function->vtbl != &dynamic_vtbl
           || ((const object_dynamic_function_t *)function)->native_disabled;
}

bool set_function_code_closure(object_t *function, object_t *closure) {
    if (!function || function->vtbl != &dynamic_vtbl
        || !object_belongs_to_process(function->process, closure))
        return false;
    object_dynamic_function_t *dynamic = (object_dynamic_function_t *)function;
    INCREF(closure);
    DECREF(dynamic->closure);
    dynamic->closure = closure;
    return true;
}

const bytecode_function_t *resolve_parent_independent_function(const object_t *function,
                                                               const bytecode_t *code) {
    if (!object_function_has_parent_independence(function) || !code)
        return NULL;
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    if (dynamic->image_identity != bytecode_image_identity(code))
        return NULL;
    for (size_t i = 0; i < code->function_count; ++i) {
        const bytecode_function_t *body = code->functions + i;
        if (body->id != dynamic->function_id)
            continue;
        if (body->file != dynamic->access.file_id || body->file >= code->file_count
            || body->body != dynamic->first_instr_id || body->parameter_count != dynamic->arg_count
            || body->instruction >= code->instructions_count)
            return NULL;
        instruction_t instruction = code->instructions[body->instruction];
        if (instruction.opcode == FUNC && instruction.flags == FUNC_FLAG_PARENT_INDEPENDENT
            && instruction.arg0 == body->parameter_count && instruction.arg1 == body->parameters)
            return body;
        return NULL;
    }
    return NULL;
}

const bytecode_t *interactive_function_origin(const object_t *function) {
    if (!function || function->vtbl != &dynamic_vtbl || !function->process
        || !function->process->interactive_function_origins
        || get_object_module(function) != function->process->module
        || find_module_files(function->process, get_object_module(function)))
        return NULL;
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    return resolve_parent_independent_function(function, dynamic->interactive_origin)
               ? dynamic->interactive_origin
               : NULL;
}

void preserve_interactive_function_origin(object_t *function, const bytecode_t *code) {
    if (!function || function->vtbl != &dynamic_vtbl || !function->process
        || !function->process->interactive_function_origins || !code || code->file_count != 1
        || get_object_module(function) != function->process->module
        || find_module_files(function->process, get_object_module(function))
        || vm_entry_bytecode(function->process, function->process->module) != code
        || !resolve_parent_independent_function(function, code))
        return;
    object_dynamic_function_t *dynamic = (object_dynamic_function_t *)function;
    // Positive proof is still bound to the executable body and image ID.
    // A fresh standalone wrapper retains immutable bytes and native bindings,
    // never the parent declaration identity or any managed closure.
    if (!dynamic->interactive_origin)
        dynamic->interactive_origin = retain_standalone_bytecode(code);
}

bool matches_native_module_method(const object_t *function,
                                  module_files_t *files,
                                  const object_t *receiver,
                                  uint32_t function_id) {
    if (!function || function->vtbl != &dynamic_vtbl || !files || !receiver || !function_id)
        return false;
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    return !dynamic->native_disabled && dynamic->access.module == module_files_identity(files)
           && dynamic->function_id == function_id && dynamic->closure == receiver
           && module_body_ignores_receiver(files, dynamic);
}

bool matches_native_local_helper(const object_t *function,
                                 module_files_t *files,
                                 module_file_t *file,
                                 uint32_t function_id) {
    if (!function || function->vtbl != &dynamic_vtbl || !files || !file || !function_id)
        return false;
    const object_dynamic_function_t *dynamic = (const object_dynamic_function_t *)function;
    return !dynamic->native_disabled && dynamic->access.module == module_files_identity(files)
           && dynamic->access.file_id == module_file_id(file) && dynamic->function_id == function_id
           && dynamic->closure == module_file_scope(file);
}

bool function_accepts_gc_participant(const object_t *function) {
    if (function->vtbl == &extension_vtbl)
        return process_has_controlled_extension_admission(function->process);
    if (function->vtbl == &dynamic_vtbl)
        return true;
    if (function->vtbl != &static_vtbl)
        return false;
    const builtin_function_t *builtin = ((const builtin_function_object_t *)function)->descriptor;
    return builtin->reviewed_wait || builtin->reviewed_callback;
}

function_access_t *get_function_access(object_t *function) {
    if (get_extension_function_binding(function))
        return &((object_extension_function_t *)function)->access;
    return function->vtbl == &dynamic_vtbl && !get_lazy_binding(function)
               ? &((object_dynamic_function_t *)function)->access
               : NULL;
}

object_t *create_transferred_function(process_t *process, object_t *source) {
    if (!object_belongs_to_process(process, source))
        return NULL;
    if (get_extension_function_binding(source)) {
        // Same-VM object copying must not rebind a module-level extension to
        // the new receiver's environment; retain the immutable function.
        INCREF(source);
        return source;
    }
    object_dynamic_function_t *original = (object_dynamic_function_t *)source;
    object_t **names = original->arg_count ? ALLOC(original->arg_count * sizeof(*names)) : NULL;
    for (size_t i = 0; i < original->arg_count; i++)
        names[i] = original->arg_names[i];
    object_t *result = create_function_object(process,
                                              names,
                                              original->arg_count,
                                              original->first_instr_id,
                                              original->closure,
                                              NULL,
                                              true);
    set_function_code_identity(result,
                               original->image_identity,
                               original->function_id,
                               original->parent_independent);
    function_access_t *access = get_function_access(result);
    clear_function_access(access, true);
    init_function_access_in_file(access, original->access.module, original->access.file_id);
    access->process = process;
    const bytecode_t *origin = interactive_function_origin(source);
    if (origin && resolve_parent_independent_function(result, origin))
        ((object_dynamic_function_t *)result)->interactive_origin =
            retain_standalone_bytecode(origin);
    return result;
}

void link_transferred_function(object_t *destination, object_t *source, transfer_t *transfer) {
    if (!object_belongs_to_process(destination->process, source)
        || get_extension_function_binding(source))
        return;
    object_dynamic_function_t *copy = (object_dynamic_function_t *)destination;
    object_dynamic_function_t *original = (object_dynamic_function_t *)source;
    object_t *closure = transfer_closure(transfer, original->closure);
    INCREF(closure);
    DECREF(copy->closure);
    copy->closure = closure;
    transfer_function_access(transfer, &copy->access, &original->access);
}

bool is_function_object(const object_t *object) {
    return object
           && (object->vtbl == &static_vtbl || object->vtbl == &extension_vtbl
               || (object->vtbl == &dynamic_vtbl && !get_lazy_binding(object)));
}

bool call_function_with_operator_receiver(object_t *function,
                                          uint16_t count,
                                          object_t *receiver,
                                          thread_t *thread) {
    if (!is_function_object(function) || !receiver
        || receiver->vtbl->type != TYPE_USER_DEFINED_OBJECT) {
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_invalid_operation();
        return false;
    }
    if (get_extension_function_binding(function))
        return extension_call(function, count, receiver, thread);
    if (function->vtbl != &static_vtbl)
        return dynamic_call_impl(function, count, receiver, thread, true);
    /* Builtins pop their arguments before execution. A tracing collection inside a builtin
       must still see those values and its receiver; C-local references alone are not roots. */
    require_object_stack_size(thread->data_stack, count);
    object_t **values = ALLOC(((size_t)count + 1) * sizeof(*values));
    values[0] = receiver;
    for (size_t i = 0; i < count; i++)
        values[i + 1] = thread->data_stack->objects[thread->data_stack->size - count + i];
    object_t *roots =
        create_read_only_array_object(thread->process, (object_array_t){values, (size_t)count + 1});
    FREE(values);
    gc_root_handle_t handle = register_gc_root(thread->process, roots);
    DECREF(roots);
    bool result = static_call(function, count, receiver, thread);
    unregister_gc_root(thread->process, handle);
    return result;
}
