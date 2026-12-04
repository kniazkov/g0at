/** @file input.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Blocking line input; analysis never reads stdin.
 */
#include "analysis/abstract_state.h"
#include "analysis/lattice.h"
#include "lib/files/file_system.h"
#include "lib/files/io.h"
#include "model/process.h"
#include "model/thread.h"
#include "registry.h"
#include "vm/gc_protocol.h"

#include <stdio.h>

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    gc_participant_t *wait = gc_call_wait_begin(thread);
    size_t depth = process_execution_suspend(thread->process);
    FFLUSH(stdout);
    string_value_t line = read_input_line(stdin);
    process_execution_resume(thread->process, depth);
    gc_call_wait_end(wait);
    if (!line.data)
        return operation_exception(get_exception_invalid_operation());
    return operation_success(create_string_object(thread->process, line));
}

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_string_element();
}

const builtin_function_t builtin_input = {.name = U"input",
                                          .reviewed_wait = true,
                                          .min_args = 0,
                                          .effects = BUILTIN_EFFECT_INPUT,
                                          .execute = execute,
                                          .interpret = interpret,
                                          .get_object = get_function_input};

object_t *get_function_input(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_input);
}
