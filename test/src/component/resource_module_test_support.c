/** @file resource_module_test_support.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Compile immutable direct-entry fixtures separately from the native ABI headers.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "common/module_compilation.h"
#include "lib/memory/allocate.h"
#include "model/module_files.h"

#include <assert.h>

module_files_t *resource_test_module(process_t *process, string_value_t source, void **owner) {
    char *utf8 = ALLOC(source.length + 1);
    for (size_t i = 0; i < source.length; ++i) {
        assert(source.data[i] < 128);
        utf8[i] = (char)source.data[i];
    }
    utf8[source.length] = 0;
    module_source_t input = {.path = "main.goat",
                             .name = "main.goat",
                             .source = utf8,
                             .length = source.length};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_t *compiled = NULL;
    module_compilation_error_t error = {0};
    assert(compile_module_sources(&sources, &compiled, &error));
    FREE(utf8);
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(process, compiled->metadata, compiled->code, &files));
    *owner = compiled;
    return files;
}

void resource_test_module_free(void *owner) {
    free_module_compilation(owner);
}
