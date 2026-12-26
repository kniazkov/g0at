/** @file module_native.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Module-local, side-effect-free native selection and single-entry ABI boundary.
 */
#include "module_native.h"

#include "lib/files/file_system.h"
#include "lib/memory/alignment.h"
#include "lib/memory/allocate.h"
#include "module/module_guards.h"
#include "module/module_json_internal.h"
#include "native_invocation.h"
#include "native_library.h"
#include "native_services.h"
#include "native_trace.h"
#include "object.h"
#include "process.h"
#include "standard_stream.h"
#include "vm/gc_protocol.h"

#include <goat/unicode.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct module_native_binding_t {
    yyjson_doc *metadata;
    bool required, unavailable, gc_resolution;
    module_native_resolver_t resolve;
    bool (*entry_guard)(void *, uint32_t);
    void *state;
    void (*cleanup)(void *);
};

typedef struct call_block_t {
    _Alignas(memory_alignment_t) struct call_block_t *next;
    size_t size;
} call_block_t;

typedef struct {
    call_block_t *blocks;
    const goat_module_string_v1 *strings;
    size_t count;
    module_native_entry_t entry;
    native_invocation_t call;
} call_memory_t;

static void *GOAT_MODULE_CALL allocate_memory(void *state, uint64_t size) {
    if (size > SIZE_MAX)
        allocation_size_add(SIZE_MAX, 1);
    call_memory_t *memory = state;
    size_t length = size ? (size_t)size : 1;
    call_block_t *block = ALLOC(allocation_size_add(sizeof(*block), length));
    block->next = memory->blocks;
    block->size = length;
    memory->blocks = block;
    observe_native_memory(true, NATIVE_MEMORY_ALLOCATE, memory, block + 1, length);
    return block + 1;
}

static void GOAT_MODULE_CALL deallocate_memory(void *state, void *pointer) {
    if (!pointer)
        return;
    call_memory_t *memory = state;
    call_block_t **link = &memory->blocks;
    while (*link && (void *)(*link + 1) != pointer)
        link = &(*link)->next;
    if (*link) {
        call_block_t *block = *link;
        *link = block->next;
        observe_native_memory(true, NATIVE_MEMORY_FREE, memory, pointer, 0);
        FREE(block);
    }
}

static void GOAT_MODULE_CALL deallocate_all(void *state) {
    call_memory_t *memory = state;
    observe_native_memory(true, NATIVE_MEMORY_BULK_BEGIN, memory, NULL, 0);
    while (memory->blocks)
        deallocate_memory(memory, memory->blocks + 1);
    observe_native_memory(true, NATIVE_MEMORY_BULK_END, memory, NULL, 0);
}

static uint32_t GOAT_MODULE_CALL is_space(uint32_t value) {
    return ISSPACE(value) ? 1 : 0;
}

static uint32_t GOAT_MODULE_CALL to_upper(uint32_t value) {
    return (uint32_t)TOUPPER(value);
}

static uint32_t GOAT_MODULE_CALL to_lower(uint32_t value) {
    return (uint32_t)TOLOWER(value);
}

/** @brief Native calls keep the caller's dynamic initialization context. */
static uint32_t GOAT_MODULE_CALL request_exit(void *state,
                                              uint32_t count,
                                              uint32_t type,
                                              int64_t code) {
    call_memory_t *memory = state;
    if (native_vm_stopping(&memory->call))
        return GOAT_MODULE_STOPPED;
    if (memory->call.output.failed)
        return GOAT_MODULE_HOST_EXCEPTION;
    submit_exit_request(&memory->call.exit_request,
                        count == 1 && type == GOAT_MODULE_INTEGER,
                        code);
    return GOAT_MODULE_HOST_EXCEPTION;
}

static void GOAT_MODULE_CALL report_frame(void *state, uint32_t id) {
    call_memory_t *memory = state;
    record_native_frame(&memory->call.frames, id);
}

static uint32_t GOAT_MODULE_CALL println_int(void *state, int64_t value) {
    native_invocation_t *call = &((call_memory_t *)state)->call;
    if (call && native_stop_observed(call))
        return GOAT_MODULE_STOPPED;
    if (!call->output.println_int)
        return GOAT_MODULE_BAD_REQUEST;
    return native_println_int(call, value) ? GOAT_MODULE_SUCCESS : GOAT_MODULE_HOST_EXCEPTION;
}

static uint32_t GOAT_MODULE_CALL begin_effect(void *state) {
    call_memory_t *memory = state;
    if (native_stop_observed(&memory->call))
        return GOAT_MODULE_STOPPED;
    native_begin_effect(&memory->call);
    return GOAT_MODULE_SUCCESS;
}

static uint32_t GOAT_MODULE_CALL poll_stop(void *state) {
    return native_stop_observed(&((call_memory_t *)state)->call) ? GOAT_MODULE_STOPPED
                                                                 : GOAT_MODULE_SUCCESS;
}

static const goat_module_services_v1 services = {
    sizeof(goat_module_services_v1),
    0,

#define GOAT_SERVICE_MODULE
#define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises) host,
#include "goat/native_services.def"
#undef GOAT_SERVICE
#undef GOAT_SERVICE_MODULE
    NULL,
    poll_stop,
};

static bool contains(const void *base, size_t size, const void *pointer, size_t length) {
    uintptr_t begin = (uintptr_t)base, address = (uintptr_t)pointer;
    return address >= begin && address - begin <= size && length <= size - (address - begin);
}

static bool readable(void *state, const void *pointer, size_t length) {
    call_memory_t *memory = state;
    for (call_block_t *block = memory->blocks; block; block = block->next)
        if (contains(block + 1, block->size, pointer, length))
            return true;
    if (contains(memory->strings, memory->count * sizeof(*memory->strings), pointer, length))
        return true;
    for (size_t i = 0; i < memory->count; i++)
        if (contains(memory->strings[i].data,
                     (size_t)memory->strings[i].length * sizeof(uint32_t),
                     pointer,
                     length))
            return true;
    return memory->entry.readable
           && memory->entry.readable(memory->entry.readable_state, pointer, length);
}

static uint32_t integer_field(const yyjson_val *value, const char *name) {
    int64_t number = 0;
    if (!goat_json_integer(yyjson_obj_get(value, name), &number) || number < 1
        || (uint64_t)number > UINT32_MAX)
        return 0;
    return (uint32_t)number;
}

bool bind_module_files_native(module_files_t *files,
                              const yyjson_val *variant,
                              bool required,
                              module_native_resolver_t resolver,
                              void *state,
                              void (*cleanup)(void *)) {
    if (!files || !variant || !resolver || module_files_native(files)
        || goat_module_abi_validate(variant) != GOAT_ABI_OK)
        return false;
    bytecode_t *code = module_files_bytecode(files);
    yyjson_val *specs = yyjson_obj_get(variant, "specializations");
    size_t i, max;
    yyjson_val *spec;
    yyjson_arr_foreach(specs, i, max, spec) {
        uint32_t id = integer_field(spec, "functionId");
        const bytecode_function_t *function = NULL;
        for (size_t j = 0; j < code->function_count; j++)
            if (code->functions[j].id == id)
                function = code->functions + j;
        yyjson_val *signature = yyjson_obj_get(spec, "signature");
        if (!function
            || yyjson_arr_size(yyjson_obj_get(signature, "arguments")) != function->parameter_count)
            return false;
    }
    size_t size = 0;
    char *json = yyjson_val_write(variant, 0, &size);
    if (!json)
        return false;
    yyjson_doc *copy = yyjson_read(json, size, 0);
    free(json);
    if (!copy)
        return false;
    module_native_binding_t *binding = CALLOC(sizeof(*binding));
    binding->metadata = copy;
    binding->required = required;
    binding->resolve = resolver;
    binding->state = state;
    binding->cleanup = cleanup;
    if (!set_module_files_native(files, binding)) {
        yyjson_doc_free(copy);
        FREE(binding);
        return false;
    }
    return true;
}

bool configure_module_native_gc_resolution(module_files_t *files, bool reviewed) {
    if (!files)
        return false;
    process_t *process = module_file_process(module_files_main(files));
    module_native_binding_t *binding = module_files_native(files);
    if (!binding || process->execution || process->gc_session || process->active_threads)
        return false;
    binding->gc_resolution = reviewed;
    return true;
}

bool configure_module_native_entry_guard(module_files_t *files, bool (*guard)(void *, uint32_t)) {
    if (!files)
        return false;
    process_t *process = module_file_process(module_files_main(files));
    module_native_binding_t *binding = module_files_native(files);
    if (!binding || process->execution || process->gc_session || process->active_threads)
        return false;
    binding->entry_guard = guard;
    return true;
}

void destroy_module_native_binding(module_native_binding_t *binding) {
    if (binding) {
        if (binding->cleanup)
            binding->cleanup(binding->state);
        yyjson_doc_free(binding->metadata);
        FREE(binding);
    }
}

static void
diagnostic(module_files_t *files, uint32_t function, const char *requirement, thread_t *thread) {
    char *name = encode_utf8_view(module_files_name(files), NULL);
    char *version = encode_utf8_view(module_files_version(files), NULL);
    size_t size = allocation_size_add(strlen(name), strlen(version));
    size = allocation_size_add(size, strlen(requirement) + 100);
    FREE(thread->native_diagnostic);
    thread->native_diagnostic = ALLOC(size);
    snprintf(thread->native_diagnostic,
             size,
             "Module %s@%s, function %u: %s",
             name,
             version,
             function,
             requirement);
    FREE(name);
    FREE(version);
}

static module_native_call_status_t failure(module_files_t *files,
                                           const native_frames_t *frames,
                                           const bytecode_function_t *function,
                                           const char *requirement,
                                           uint32_t status,
                                           thread_t *thread) {
    thread->process->native_failed = true;
    broadcast_os_condition(thread->process->threads_changed);
    thread->native_status = status ? status : GOAT_MODULE_BAD_REQUEST;
    diagnostic(files, function->id, requirement, thread);
    clear_exception(&thread->exception);
    thread->exception.trace = resolve_native_trace(
        thread->context,
        (native_trace_entry_t){module_files_identity(files), function->file, function->body},
        module_files_bytecode(files),
        frames);
    return MODULE_NATIVE_ERROR;
}

static bool
convert_argument(object_t *object, goat_module_value_v1 *value, goat_module_string_v1 *string) {
    if (object == get_null_object()) {
        value->tag = GOAT_MODULE_NULL;
    } else if (is_integer_object(object)) {
        value->tag = GOAT_MODULE_INTEGER;
        int64_t number = get_object_integer_value(object).value;
        memcpy(&value->payload, &number, sizeof(number));
    } else if (is_real_object(object)) {
        value->tag = GOAT_MODULE_REAL;
        double number = get_object_real_value(object).value;
        memcpy(&value->payload, &number, sizeof(number));
    } else if (is_character_object(object)) {
        value->tag = GOAT_MODULE_CHARACTER;
        value->payload = (uint32_t)get_object_integer_value(object).value;
    } else if (object->vtbl->type == TYPE_BOOLEAN) {
        value->tag = GOAT_MODULE_BOOLEAN;
        value->payload = get_object_boolean_value(object) ? 1 : 0;
    } else if (object->vtbl->type == TYPE_STRING) {
        string_value_t text = convert_object_to_string(object);
        string->data = (const uint32_t *)text.data;
        string->length = text.length;
        value->tag = GOAT_MODULE_STRING;
        value->payload = (uintptr_t)string;
    } else {
        return false;
    }
    return true;
}

static object_t *convert_result(const goat_module_value_v1 *value, process_t *process) {
    switch (value->tag) {
        case GOAT_MODULE_NULL:
            return get_null_object();
        case GOAT_MODULE_BOOLEAN:
            return get_boolean_object(value->payload != 0);
        case GOAT_MODULE_CHARACTER:
            return create_character_object(process, (gchar_t)value->payload);
        case GOAT_MODULE_INTEGER: {
            int64_t number;
            memcpy(&number, &value->payload, sizeof(number));
            return create_integer_object(process, number);
        }
        case GOAT_MODULE_REAL: {
            double number;
            memcpy(&number, &value->payload, sizeof(number));
            return create_real_number_object(process, number);
        }
        default: {
            const goat_module_string_v1 *string = (const void *)(uintptr_t)value->payload;
            return create_string_object(
                process,
                (string_value_t){(const gchar_t *)string->data, (size_t)string->length, false});
        }
    }
}

module_native_call_status_t call_module_native(module_files_t *files,
                                               uint32_t file_id,
                                               uint32_t function_id,
                                               instr_index_t body,
                                               size_t formal_count,
                                               uint16_t actual_count,
                                               thread_t *thread) {
    if (thread->process->native_failed)
        return MODULE_NATIVE_ERROR;
    module_native_binding_t *binding = module_files_native(files);
    if (!binding || binding->unavailable)
        return MODULE_NATIVE_FALLBACK;
    const bytecode_t *code = module_files_bytecode(files);
    const bytecode_function_t *function = NULL;
    for (size_t i = 0; i < code->function_count; i++)
        if (code->functions[i].id == function_id && code->functions[i].body == body
            && code->functions[i].file == file_id)
            function = code->functions + i;
    if (!function || function->parameter_count != formal_count)
        return MODULE_NATIVE_FALLBACK;
    /* Guards and purity proofs use a null-padded formal projection. The ABI
       receives the original actual vector, including every extra argument. */
    size_t storage_count = formal_count > actual_count ? formal_count : actual_count;
    goat_module_value_v1 *arguments =
        CALLOC(allocation_size_multiply(storage_count, sizeof(*arguments)));
    goat_module_string_v1 *strings =
        CALLOC(allocation_size_multiply(storage_count, sizeof(*strings)));
    call_memory_t memory = {.strings = strings,
                            .count = storage_count,
                            .call.exit_request = {.initializing = thread->initialization_depth != 0,
                                                  .vm_local = thread->process->native_vm_exit}};
    module_native_call_status_t outcome = MODULE_NATIVE_FALLBACK;
    for (size_t i = 0; i < actual_count; i++) {
        object_t *arg = peek_object_from_stack(thread->data_stack, actual_count - 1 - i);
        if (!convert_argument(arg, arguments + i, strings + i)
            || !goat_module_value_valid(arguments + i, readable, &memory))
            goto done;
    }
    yyjson_val *specs = yyjson_obj_get(yyjson_doc_get_root(binding->metadata), "specializations");
    yyjson_val *selected = NULL, *spec;
    size_t i, max;
    yyjson_arr_foreach(specs, i, max, spec) {
        if (integer_field(spec, "functionId") == function->id
            && goat_module_guard_matches(spec, formal_count, arguments)) {
            if (selected) {
                outcome = failure(files,
                                  &memory.call.frames,
                                  function,
                                  "ambiguous native specialization guards",
                                  GOAT_MODULE_BAD_REQUEST,
                                  thread);
                goto done;
            }
            selected = spec;
        }
    }
    if (!selected || !native_stack_has_headroom())
        goto done;
    const char *symbol = yyjson_get_str(yyjson_obj_get(selected, "symbol"));
    uint32_t specialization = integer_field(selected, "specializationId");
    if (binding->entry_guard && !binding->entry_guard(binding->state, specialization))
        goto done;
    gc_participant_t *resolution_wait = binding->gc_resolution ? gc_call_wait_begin(thread) : NULL;
    bool resolved = binding->resolve(binding->state, specialization, symbol, &memory.entry);
    gc_call_wait_end(resolution_wait);
    /* Loading can release the execution lock. A different thread may terminate
       the run during I/O; do not begin native code or replace its exit status. */
    if (thread->process->native_failed || process_stop_requested(thread->process)) {
        outcome = MODULE_NATIVE_ERROR;
        goto done;
    }
    if (!resolved || !memory.entry.adapter) {
        if (binding->required || memory.entry.integrity_failed) {
            outcome = failure(files,
                              &memory.call.frames,
                              function,
                              memory.entry.failure_reason
                                  ? memory.entry.failure_reason
                                  : "selected native library or ABI could not be resolved",
                              GOAT_MODULE_EXTERNAL_ERROR,
                              thread);
        } else {
            if (!memory.entry.link_unavailable)
                binding->unavailable = true;
            if (!memory.entry.failure_reported) {
                diagnostic(files, function->id, "native library unavailable; using VM", thread);
                FPRINTF(stderr, "%s\n", thread->native_diagnostic);
                FREE(thread->native_diagnostic);
                thread->native_diagnostic = NULL;
            }
        }
        goto done;
    }
    /* A marker proves the entered image, not separate imports. Fail closed
       until the whole cross-image call chain can carry the same guarantee. */
    if (thread->process->native_poll_required
        && (!memory.entry.stop_poll_capable || memory.entry.imports))
        goto done;
    /* Services have a size-gated optional tail. Older adapters continue to see
       the original prefix, and separate invocations never overwrite each other. */
    /* Resolution can suspend the execution lock. Confirm the live gate again
       before adapter entry without retaining a model pointer in the resolver. */
    if (binding->entry_guard && !binding->entry_guard(binding->state, specialization))
        goto done;
    goat_module_services_v1 invocation_services;
    goat_module_context_v1 context = {&services, &memory};
    if (memory.entry.imports) {
        invocation_services = services;
        invocation_services.imports = memory.entry.imports;
        context.services = &invocation_services;
    }
    goat_module_value_v1 result;
    uint32_t native_status;
    uint32_t result_tag =
        goat_module_result_tag(yyjson_obj_get(yyjson_obj_get(selected, "signature"), "result"),
                               true);
    memory.call.vm_stop = &thread->process->stop_status;
    bind_native_output(thread->process, &memory.call.output);
    thread->native_attempts++;
    gc_participant_t *wait = gc_call_wait_begin(thread);
    bool foreign = !memory.entry.stop_poll_capable || memory.entry.imports;
    if (foreign)
        enter_process_foreign_activation(thread->process);
    size_t depth = process_execution_suspend(thread->process);
    goat_module_abi_error error = goat_module_abi_invoke(memory.entry.adapter,
                                                         result_tag,
                                                         &context,
                                                         actual_count,
                                                         arguments,
                                                         &result,
                                                         readable,
                                                         &memory,
                                                         &native_status);
    process_execution_resume(thread->process, depth);
    if (foreign)
        leave_process_foreign_activation(thread->process);
    gc_call_wait_end(wait);
    if (memory.call.exit_request.accepted)
        commit_native_vm_exit(thread->process, memory.call.exit_request.code);
    /* Do not convert a late result or turn a late backend error into the VM's
       outcome. The snapshot and invocation are still owned on this path. */
    if (native_vm_stopping(&memory.call)) {
        thread->process->native_terminal_stop = true;
        outcome = MODULE_NATIVE_ERROR;
        goto done;
    }
    if (native_service_failed(&memory.call) && native_status == GOAT_MODULE_HOST_EXCEPTION) {
        publish_native_service_error(thread, &memory.call);
        /* A language exception requested through the host is not a broken ABI.
           The operation already happened, so it must never replay on the VM. */
        if (!thread->exception.trace)
            thread->exception.trace = resolve_native_trace(
                thread->context,
                (native_trace_entry_t){module_files_identity(files), file_id, body},
                code,
                &memory.call.frames);
        outcome = MODULE_NATIVE_ERROR;
        goto done;
    }
    if (!native_service_failed(&memory.call) && native_status == GOAT_MODULE_DIVISION_BY_ZERO) {
        /* Unlike PURE_RETRY, an arithmetic exception commits this invocation. */
        clear_exception(&thread->exception);
        thread->exception.value = get_exception_division_by_zero();
        thread->exception.trace = resolve_native_trace(
            thread->context,
            (native_trace_entry_t){module_files_identity(files), file_id, body},
            code,
            &memory.call.frames);
        outcome = MODULE_NATIVE_ERROR;
        goto done;
    }
    if (native_service_failed(&memory.call))
        error = GOAT_ABI_CALL_FAILED;
    if (native_replay_allowed(&memory.call) && !thread->process->exit_requested
        && !thread->process->native_failed && error == GOAT_ABI_CALL_FAILED
        && native_status == GOAT_MODULE_PURE_RETRY
        && module_function_is_pure(files, function->id, formal_count, arguments)) {
        outcome = MODULE_NATIVE_RETRY;
        goto done;
    }
    if (error != GOAT_ABI_OK) {
        outcome = failure(files,
                          &memory.call.frames,
                          function,
                          error == GOAT_ABI_VALUE
                              ? "native result violates declared ABI type or value representation"
                              : "native adapter failed after entry; VM replay is forbidden",
                          native_status == UINT32_MAX ? GOAT_MODULE_BAD_REQUEST : native_status,
                          thread);
        goto done;
    }
    object_t *value = convert_result(&result, thread->process);
    for (uint16_t j = 0; j < actual_count; j++) {
        object_t *arg = pop_object_from_stack(thread->data_stack);
        DECREF(arg);
    }
    push_object_onto_stack(thread->data_stack, value);
    thread->native_successes++;
    thread->instr_id++;
    outcome = MODULE_NATIVE_COMPLETE;
done:
    deallocate_all(&memory);
    FREE(strings);
    FREE(arguments);
    return outcome;
}
