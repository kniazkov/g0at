/**
 * @file context.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implements the creation, management, and destruction of execution contexts in the Goat
 * programming language.
 */

#include "context.h"

#include "array.h"
#include "lib/memory/allocate.h"
#include "object.h"
#include "process.h"

#include <assert.h>

object_t *get_this_key() {
    static object_static_string_t storage;
    return get_static_string_object(&storage, U"this");
}

context_t *
create_context_with_protos(process_t *process, context_t *caller, object_array_t protos) {
    context_t *ctx =
        create_context_with_protos_in_file(process,
                                           caller,
                                           protos,
                                           caller->module ? caller->module : process->module,
                                           caller->module ? caller->access.file_id : 0);
    if (!ctx)
        return NULL;
    if (caller->module) {
        add_lexical_scope(&ctx->access, caller->data);
        inherit_function_access(&ctx->access, &caller->access);
    }
    return ctx;
}

context_t *create_context_with_protos_in_module(process_t *process,
                                                context_t *caller,
                                                object_array_t protos,
                                                module_t *module) {
    return create_context_with_protos_in_file(process, caller, protos, module, 0);
}

/** @brief Initialize control flow independently of lexical storage ownership. */
static context_t *create_frame(context_t *caller, module_t *module) {
    context_t *ctx = (context_t *)ALLOC(sizeof(context_t));
    ctx->module = retain_module_identity(module);
    ctx->arguments = NULL;
    ctx->call_receiver = NULL;
    ctx->operator_call = false;
    ctx->lazy_initializer = false;
    ctx->init_snapshot = NULL;
    ctx->init_index = 0;
    ctx->init_origin = BAD_INSTR_INDEX;
    ctx->operator_policy = OPERATOR_RESULT_VALUE;
    ctx->operator_origin = BAD_INSTR_INDEX;
    ctx->native_disabled = caller->native_disabled;
    ctx->native_receiver_scope = caller->native_receiver_scope;
    ctx->callback_boundary = false;
    ctx->file_initialization_boundary = false;
    ctx->iteration_index = 0;
    ctx->pending_flow = FLOW_NORMAL;
    ctx->pending_value = NULL;
    ctx->pending_trace = NULL;
    ctx->instruction = BAD_INSTR_INDEX;
    ctx->pending_address = BAD_INSTR_INDEX;
    ctx->previous = caller;
    ctx->control_flow = FLOW_NORMAL;
    ctx->jump_address[0] = BAD_INSTR_INDEX;
    ctx->jump_address[1] = BAD_INSTR_INDEX;
    ctx->ret_value_index = caller->ret_value_index;
    ctx->unwinding_index = BAD_STACK_INDEX;
    return ctx;
}

context_t *adopt_initializer_context(context_t *caller, object_t *data, function_access_t access) {
    context_t *ctx = create_frame(caller, access.module);
    ctx->data = data;
    ctx->access = access;
    ctx->lazy_initializer = true;
    return ctx;
}

context_t *create_context_with_protos_in_file(process_t *process,
                                              context_t *caller,
                                              object_array_t protos,
                                              module_t *module,
                                              uint32_t file_id) {
    if (!process || !caller || !protos.size || !objects_belong_to_process(process, protos)
        || !object_belongs_to_process(process, caller->data))
        return NULL;
    context_t *ctx = create_frame(caller, module);
    ctx->data = create_user_defined_object_in_file(process, protos, ctx->module, file_id);
    set_inheritance_prototype_count(ctx->data, 0);
    init_function_access_in_file(&ctx->access, module, file_id);
    ctx->access.process = process;
    add_function_access_domain(&ctx->access, get_object_access_domain(ctx->data));
    return ctx;
}

context_t *create_context(process_t *process, context_t *caller, object_t *proto) {
    if (!proto && caller == get_root_context())
        proto = &process->builtins;
    return create_context_with_protos(process,
                                      caller,
                                      (object_array_t){proto ? &proto : &caller->data, 1});
}

context_t *destroy_context(context_t *context) {
    destroy_init_snapshot(context->init_snapshot);
    clear_function_access(&context->access, true);
    /* The `this` property is a weak self-reference (see create_property), so releasing the
       context's reference does not leave a cycle behind and never mutates the data object,
       which may still be reachable from the program (e.g. returned from the call or captured
       by a closure). */
    DECREF(context->data);
    DECREFIF(context->arguments);
    DECREFIF(context->call_receiver);
    DECREFIF(context->pending_value);
    release_exception_trace(context->pending_trace);
    release_module_identity(context->module);
    context_t *previous = context->previous;
    FREE(context);
    return previous;
}

bool capture_context_arguments(context_t *context, object_array_t arguments) {
    if (!objects_belong_to_process(context->data->process, arguments))
        return false;
    assert(!context->arguments);
    context->arguments = create_read_only_array_object(context->data->process, arguments);
    return true;
}

object_t *get_context_arguments(const context_t *context) {
    for (; context; context = context->previous) {
        if (context->file_initialization_boundary)
            return NULL;
        if (context->control_flow == FLOW_RETURN)
            return context->arguments;
    }
    return NULL;
}
