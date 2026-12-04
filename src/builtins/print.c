/** @file print.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Runtime and abstract implementations of print.
 */
#include "analysis/abstract_state.h"
#include "analysis/lattice.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "model/context.h"
#include "model/process.h"
#include "model/thread.h"
#include "registry.h"
#include "vm/gc_protocol.h"

/** @brief Runtime executor; the shared caller has checked minimum arity. */
static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    exception_t failure = gc_observe_object(thread, args[0]);
    if (failure.value) {
        INCREF(failure.value);
        return (operation_result_t){failure.value, true, failure.trace};
    }
    string_value_t str = object_to_string_with_access(args[0], &thread->context->access);
    if (str.data) {
        gc_participant_t *wait = gc_call_wait_begin(thread);
        size_t depth = process_execution_suspend(thread->process);
        print_utf8_view(VALUE_TO_VIEW(str));
        process_execution_resume(thread->process, depth);
        gc_call_wait_end(wait);
        FREE_STRING(str);
    }
    return operation_success(get_null_object());
}

/** @brief Normal-result domain; does not execute runtime effects. */
static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_null_element();
}

const builtin_function_t builtin_print = {.name = U"print",
                                          .reviewed_wait = true,
                                          .min_args = 1,
                                          .effects = BUILTIN_EFFECT_OUTPUT,
                                          .execute = execute,
                                          .interpret = interpret,
                                          .get_object = get_function_print};

object_t *get_function_print(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_print);
}
