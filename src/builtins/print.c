/** @file print.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Runtime and abstract implementations of print.
 */
#include "print.h"

#include "analysis/abstract_state.h"
#include "analysis/lattice.h"
#include "lib/memory/allocate.h"
#include "model/context.h"
#include "model/standard_stream.h"
#include "model/thread.h"
#include "registry.h"
#include "vm/gc_protocol.h"

operation_result_t print_value(object_t *value, bool newline, thread_t *thread) {
    string_value_t str = EMPTY_STRING_VALUE;
    if (value) {
        exception_t failure = gc_observe_object(thread, value);
        if (failure.value) {
            INCREF(failure.value);
            return (operation_result_t){failure.value, true, failure.trace};
        }
        str = object_to_string_with_access(value, &thread->context->access);
    }
    operation_result_t result = print_standard_output(thread, VALUE_TO_VIEW(str), newline);
    FREE_STRING(str);
    return result;
}

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    return print_value(args[0], false, thread);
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
