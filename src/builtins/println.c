/** @file println.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Runtime and abstract implementations of println.
 */
#include "print.h"
#include "registry.h"

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    return print_value(count ? args[0] : NULL, true, thread);
}

/** @brief Shares print's normal-result domain without performing output. */
static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return builtin_print.interpret(state, args, count);
}

const builtin_function_t builtin_println = {.name = U"println",
                                            .reviewed_wait = true,
                                            .min_args = 0,
                                            .effects = BUILTIN_EFFECT_OUTPUT,
                                            .execute = execute,
                                            .interpret = interpret,
                                            .get_object = get_function_println};

object_t *get_function_println(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_println);
}
