/** @file open.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Open a binary file stream.
 */
#include "analysis/abstract_state.h"
#include "analysis/lattice.h"
#include "model/file_stream.h"
#include "registry.h"

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_top_element();
}

const builtin_function_t builtin_open = {.name = U"open",
                                         .reviewed_wait = true,
                                         .min_args = 1,
                                         .effects = BUILTIN_EFFECT_INPUT | BUILTIN_EFFECT_OUTPUT,
                                         .execute = open_file_stream,
                                         .interpret = interpret,
                                         .get_object = get_function_open};

object_t *get_function_open(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_open);
}
