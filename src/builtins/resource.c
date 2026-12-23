/** @file resource.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Open a read-only resource of the executing module.
 */
#include "analysis/lattice.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/context.h"
#include "model/module_files.h"
#include "model/module_resource_stream.h"
#include "model/thread.h"
#include "module/module_resource_path.h"
#include "registry.h"

static operation_result_t execute(object_t **args, uint16_t count, thread_t *thread) {
    if (count != 1 || args[0]->vtbl->type != TYPE_STRING)
        return operation_exception(get_exception_invalid_argument());

    string_value_t name = convert_object_to_string(args[0]);
    size_t size = 0;
    char *encoded = encode_utf8_view(VALUE_TO_VIEW(name), &size);
    FREE_STRING(name);
    if (!goat_resource_path(encoded, size)) {
        FREE(encoded);
        return operation_exception(get_exception_invalid_argument());
    }

    /* The running lexical frame identifies the declaring module even after
       returning a function, importing it through a facade or calling back.
       Never search the caller's module or a filesystem directory. */
    module_files_t *files =
        find_module_files(thread->process, thread->context ? thread->context->access.module : NULL);
    // The encoded name has independent native ownership across the unlocked wait.
    operation_result_t result =
        open_module_resource_stream(module_files_resources(files),
                                    (zip_view_t){(const uint8_t *)encoded, size},
                                    thread);
    FREE(encoded);
    return result;
}

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_top_element();
}

const builtin_function_t builtin_resource = {.name = U"resource",
                                             .reviewed_wait = true,
                                             .min_args = 1,
                                             .effects = BUILTIN_EFFECT_INPUT,
                                             .execute = execute,
                                             .interpret = interpret,
                                             .get_object = get_function_resource};

object_t *get_function_resource(void) {
    static builtin_function_object_t object;
    return get_builtin_function_object(&object, &builtin_resource);
}
