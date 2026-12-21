/**
 * @file context.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the structure and behavior for the execution context in the Goat programming
 * language.
 */

#pragma once

#include "access.h"
#include "common/control_flow.h"
#include "common/types.h"
#include "exception.h"
#include "init_snapshot.h"
#include "object.h"
#include "operator.h"

#include <stdbool.h>

typedef struct object_t object_t;
typedef struct context_t context_t;
typedef struct process_t process_t;

/** @brief The execution context in the Goat programming language. */
struct context_t {
    /** @brief Owned execution-module identity, separate from the caller's module. */
    module_t *module;
    /** @brief Owned snapshot of lexical rights; fixed before this context starts executing. */
    function_access_t access;
    /** @brief A data associated with the current execution context. */
    object_t *data;
    /** @brief Owned immutable snapshot of this call's actual values, or NULL outside a call. */
    object_t *arguments;

    /** @brief Owned explicit this for a method/operator frame, never inherited by new scopes. */
    object_t *call_receiver;
    /** @brief Post-return contract; discarded, not executed, during exception unwinding. */
    bool operator_call;
    bool lazy_initializer; /**< The return slot roots the binding until publication. */
    /** @brief Owned constructor chain while INHERIT waits for method returns. */
    init_snapshot_t *init_snapshot;
    size_t init_index;         /**< Next function, advanced before invocation to prevent replay. */
    instr_index_t init_origin; /**< INHERIT instruction resumed after each discarded result. */
    operator_result_policy_t operator_policy;
    instr_index_t operator_origin;

    /** @brief Inherited by retry descendants, discarded on return or exception unwinding. */
    bool native_disabled;
    /** @brief Receiver-sensitive lexical scope; disables typed closures, not safe callees. */
    bool native_receiver_scope;
    /** @brief Returns escaping throws to the builtin that invoked this callback. */
    bool callback_boundary;

    /** @brief Stops VM transfers at a synchronously executed file initializer. */
    bool file_initialization_boundary;

    /** @brief Next offset in a for-in snapshot retained on the operand stack. */
    size_t iteration_index;
    /** @brief Suspended transfer owned by a running finally context. */
    control_flow_t pending_flow;
    object_t *pending_value;
    const exception_trace_t *pending_trace; /**< Owned origin of a suspended throw. */
    instr_index_t instruction;              /**< Last instruction executed in this context. */
    instr_index_t pending_address;

    /** @brief A pointer to the previous context in the stack. */
    context_t *previous;

    /**
     * @brief Control-flow mode handled by this context.
     *
     * Defines which non-local control-flow transfer stops unwinding at this context.
     */
    control_flow_t control_flow;

    /**
     * @brief Jump targets used when unwinding this context.
     *
     * Slot 0 resumes the caller for FLOW_RETURN or enters the handler for FLOW_THROW.
     */
    instr_index_t jump_address[2];

    /**
     * @brief Stack index for the return value of a function.
     *
     * Before a function call, a placeholder (e.g., null) is pushed onto the stack at this index.
     * When the function returns via the RET opcode, the placeholder is replaced with the actual
     * return value, making it accessible to the caller.
     */
    stack_index_t ret_value_index;

    /**
     * @brief Stack index to unwind to after exiting the context.
     *
     * The stack size before entering the current context.
     */
    stack_index_t unwinding_index;
};

/** @brief Returns the static string object used as the `this` property key. */
object_t *get_this_key();

/** @brief Retrieves the singleton instance of the root context. */
context_t *get_root_context();
/** All builtin names visible to the compiler, including standard streams and Process. */
object_array_t get_root_binding_keys(void);

/** @brief Move the saved environment into a new control frame without introducing a scope. */
context_t *adopt_initializer_context(context_t *caller, object_t *data, function_access_t access);

/** @brief Creates a context linked to caller; NULL proto uses the caller data as prototype. */
context_t *create_context(process_t *process, context_t *caller, object_t *proto);

/** @brief Creates a context with an explicit prototype array (e.g. closure and receiver). */
context_t *create_context_with_protos(process_t *process, context_t *caller, object_array_t protos);
/** @brief Creates a call context in the callee's declaring module. */
context_t *create_context_with_protos_in_module(process_t *process,
                                                context_t *caller,
                                                object_array_t protos,
                                                module_t *module);

/** @brief Creates a frame with the callee's stable source-file identity. */
context_t *create_context_with_protos_in_file(process_t *process,
                                              context_t *caller,
                                              object_array_t protos,
                                              module_t *module,
                                              uint32_t file_id);

/** @brief Releases the context and its data reference; returns the previous context. */
context_t *destroy_context(context_t *context);

/** @brief Captures borrowed actual values once, before parameter binding; excludes this. */
bool capture_context_arguments(context_t *context, object_array_t arguments);
/** @brief Borrowed actual values for the innermost call; never crosses a file initializer. */
object_t *get_context_arguments(const context_t *context);
