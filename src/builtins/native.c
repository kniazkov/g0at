/** @file native.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bind a local extension key without selection, extraction or loading.
 */
#include "analysis/lattice.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/context.h"
#include "model/extension_function.h"
#include "model/thread.h"
#include "registry.h"

#include <string.h>

static operation_result_t unknown_key(process_t *process) {
    return operation_exception(
        create_string_object(process, STATIC_STRING(U"Unknown local extension key")));
}

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    if (count != 1 || args[0]->vtbl->type != TYPE_STRING)
        return operation_exception(get_exception_invalid_argument());
    string_value_t text = convert_object_to_string(args[0]);
    size_t size = 0;
    char *key = encode_utf8_view(VALUE_TO_VIEW(text), &size);
    FREE_STRING(text);
    if (!key || !size || memchr(key, 0, size)) {
        FREE(key);
        return unknown_key(thread->process);
    }
    const function_access_t *access = thread->context ? &thread->context->access : NULL;
    object_t *function = access ? create_extension_function_object(thread->process,
                                                                   access->module,
                                                                   access->file_id,
                                                                   key,
                                                                   size)
                                : NULL;
    FREE(key);
    return function ? operation_success(function) : unknown_key(thread->process);
}

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    (void)state;
    (void)args;
    // Binding depends on verified runtime metadata. Do not assert a body or
    // a constant callable identity, or fold the diagnostic for an unknown key.
    return count == 1 ? make_top_element() : make_bottom_element();
}

const builtin_function_t builtin_native = {.name = U"native",
                                           .min_args = 1,
                                           .effects = BUILTIN_EFFECT_INPUT,
                                           .execute = execute,
                                           .interpret = interpret,
                                           .get_object = get_function_native};

object_t *get_function_native(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_native);
}
