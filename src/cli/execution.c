/** @file execution.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Manage CLI execution and the resource boundary between REPL commands.
 */
#include "execution.h"

#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/array.h"
#include "model/context.h"
#include "model/extension_runtime.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc_policy.h"

/** Publish only a complete array. No host strings are retained by the process. */
static bool copy_script_arguments(process_t *process, const vector_t *arguments) {
    if (!arguments || !arguments->size)
        return true;
    object_t **items = ALLOC(arguments->size * sizeof(*items));
    size_t count = 0;
    for (; count < arguments->size; ++count) {
        string_value_t value = decode_utf8(arguments->data[count]);
        if (!value.data)
            break;
        items[count] = create_string_object(process, value);
    }
    if (count == arguments->size)
        process->current_process.arguments =
            create_read_only_array_object(process, (object_array_t){items, count});
    for (size_t i = 0; i < count; ++i)
        DECREF(items[i]);
    FREE(items);
    return process->current_process.arguments != NULL;
}

bool configure_cli_execution(process_t *process,
                             const vector_t *arguments,
                             process_registration_t *registration,
                             native_execution_mode_t child_native_mode,
                             extension_host_t *extension_host) {
    process_execution_enter(process);
    bool ready = configure_gc_policy(process, GC_POLICY_DEFAULT_MIN_BYTES, true)
                 && configure_resource_cleanup(process, true, true)
                 && copy_script_arguments(process, arguments) && configure_native_vm_exit(process)
                 && (!registration || configure_process_host_registration(process, registration));
    if (ready) {
        process->child_native_mode = child_native_mode;
        ready = prepare_process_extension_host(process, extension_host);
    }
    process_execution_leave(process);
    return ready;
}

void prepare_interactive_line(process_t *process,
                              interactive_session_t *session,
                              instr_index_t entry) {
    thread_t *thread = process->main_thread;
    process_execution_enter(process);
    resource_release_scope_t scope = {0};
    enter_resource_release_scope(&scope, process, true);
    /* Restore a clean top-level frame while keeping the session context alive. */
    while (thread->context != get_root_context()
           && thread->context->previous != get_root_context()) {
        thread->context = destroy_context(thread->context);
    }
    if (thread->context == get_root_context()) {
        /* The session context was unwound by an uncaught exception. Recreate it so that
           its data object keeps its identity: functions created earlier hold a reference
           to that object as their closure environment, and declaring new variables must
           extend the very same object rather than a child of it. */
        thread->context = create_context(process, thread->context, NULL);
        if (session->variables != NULL) {
            DECREF(thread->context->data);
            INCREF(session->variables);
            thread->context->data = session->variables;
        }
    }
    /* Keep the session data rooted across exception unwinding. */
    if (session->variables != thread->context->data) {
        unregister_gc_root(process, session->root);
        session->variables = thread->context->data;
        session->root = register_gc_root(process, session->variables);
    }
    while (thread->data_stack->size) {
        object_t *value = pop_object_from_stack(thread->data_stack);
        DECREF(value);
    }
    thread->instr_id = entry;
    thread->args_count = 0;
    clear_exception(&thread->exception);
    resource_cleanup_batch_t cleanup = leave_resource_release_scope(&scope);
    process_execution_leave(process);
    drain_resource_cleanup_batch(&cleanup);
}
