/** @file callable.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Tests whether the VM can select a target without invoking it.
 */
#include "analysis/lattice.h"
#include "model/context.h"
#include "model/operator.h"
#include "model/thread.h"
#include "registry.h"
#include "vm/gc.h"

#include <stdlib.h>

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    gc_root_scope_t owners = {0};
    /* Access to an inherited member may wait for an in-flight included file.
       The builtin wrapper has already removed all actuals from the operand stack. */
    if (args[0]->vtbl->type == TYPE_USER_DEFINED_OBJECT
        && !enter_gc_root_scope(&owners, thread->process, args, count))
        abort();
    bool result = is_callable_object(&thread->context->access, args[0]);
    leave_gc_root_scope(&owners);
    return operation_success(get_boolean_object(result));
}

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    (void)state;
    (void)args;
    /* A mutable handler can change while the receiver's identity stays the same. */
    return count ? make_boolean_element() : make_bottom_element();
}

const builtin_function_t builtin_callable = {.name = U"callable",
                                             .min_args = 1,
                                             .effects = BUILTIN_EFFECT_NONE,
                                             .execute = execute,
                                             .interpret = interpret,
                                             .get_object = get_function_callable};

object_t *get_function_callable(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_callable);
}
