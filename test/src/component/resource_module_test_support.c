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
#include "vm/module_writer.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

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

/** Compile a real nested include chain; main owns the independent worker. */
module_files_t *resource_test_initializer(process_t *process,
                                          string_value_t main_source,
                                          const gchar_t *body,
                                          void **owner) {
    string_value_t leaf = {.data = (gchar_t *)body, .length = 0};
    while (body[leaf.length])
        ++leaf.length;
    string_value_t texts[] = {main_source, {0}, leaf};
    const char *names[] = {"main.goat", "init.goat", "leaf.goat"};
    module_source_t input[3] = {0};
    size_t targets[] = {1, 2};
    for (size_t i = 0; i < 3; ++i) {
        char *source;
        if (i == 1) {
            const char *middle = "var held=[21];include \"leaf.goat\";if(held[0]!=21)throw 9;";
            source = ALLOC(strlen(middle) + 1);
            strcpy(source, middle);
        } else {
            source = ALLOC(texts[i].length + 1);
            for (size_t j = 0; j < texts[i].length; ++j) {
                assert(texts[i].data[j] < 128);
                source[j] = (char)texts[i].data[j];
            }
            source[texts[i].length] = 0;
        }
        input[i] = (module_source_t){.path = (char *)names[i],
                                     .name = (char *)names[i],
                                     .source = source,
                                     .length = strlen(source)};
        source_include_error_t error = {0};
        assert(parse_source_includes(input[i].path,
                                     source,
                                     input[i].length,
                                     &input[i].includes,
                                     &error));
        if (i < 2)
            input[i].targets = &targets[i];
    }
    module_sources_t sources = {.files = input, .count = 3};
    module_compilation_t *compiled = NULL;
    module_compilation_error_t error = {0};
    assert(compile_module_sources(&sources, &compiled, &error));
    for (size_t i = 0; i < 3; ++i) {
        clear_source_includes(&input[i].includes);
        FREE(input[i].source);
    }
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(process, compiled->metadata, compiled->code, &files));
    *owner = compiled;
    return files;
}

#include "vm/module_writer.h"

#include <stdio.h>

module_files_t *resource_test_import(process_t *process,
                                     string_value_t source,
                                     const gchar_t *body,
                                     module_files_t **dependency,
                                     void **owner,
                                     void **dependency_owner) {
    static const gchar_t entry[] = U"include \"init.goat\";";
    *dependency = resource_test_initializer(
        process,
        (string_value_t){entry, sizeof(entry) / sizeof(*entry) - 1, false},
        body,
        dependency_owner);
    module_compilation_t *dep = *dependency_owner;
    fs_error_t fs = {0};
    char *tmp = temporary_fs_directory(&fs);
    assert(tmp);
    char prefix[4096];
    assert(snprintf(prefix, sizeof(prefix), "%s/goat-import-", tmp) < (int)sizeof(prefix));
    FREE(tmp);
    char *dir = create_fs_temporary(prefix, true, NULL, &fs);
    assert(dir);
    char folder[4096], archive[4096];
    assert(snprintf(folder, sizeof(folder), "%s/main", dir) < (int)sizeof(folder));
    assert(create_fs_directory(folder, &fs));
    assert(snprintf(archive, sizeof(archive), "%s/0.gbin", folder) < (int)sizeof(archive));
    module_writer_input_t wire = {.metadata = dep->metadata,
                                  .bytecode = {dep->code->buffer, dep->code->buffer_size}};
    module_writer_error_t write_error = {0};
    assert(module_write_file(archive, &wire, NULL, &write_error) == MODULE_WRITER_OK);
    char *utf8 = ALLOC(source.length + 1);
    for (size_t i = 0; i < source.length; ++i)
        utf8[i] = (char)source.data[i];
    utf8[source.length] = 0;
    module_source_t input = {.path = "consumer.goat",
                             .name = "consumer.goat",
                             .source = utf8,
                             .length = source.length};
    module_sources_t sources = {.files = &input, .count = 1};
    module_imports_t *imports = NULL;
    module_imports_error_t import_error = {0};
    assert(!module_imports_collect(&sources, 0, &imports, &import_error));
    module_search_t *search = NULL;
    module_search_error_t search_error = {0};
    assert(!prepare_module_search(archive, dir, NULL, &search, &search_error));
    module_dependencies_t *bindings = NULL;
    module_dependencies_error_t binding_error = {0};
    assert(!bind_source_dependencies(imports, search, NULL, &bindings, &binding_error));
    module_compilation_t *compiled = NULL;
    module_compilation_error_t error = {0};
    assert(compile_module_sources_with_dependencies(&sources, bindings, &compiled, &error));
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(process, compiled->metadata, compiled->code, &files));
    bool bound = false;
    for (size_t i = 0; i < compiled->code->instructions_count; ++i) {
        instruction_t instruction = compiled->code->instructions[i];
        if (instruction.opcode == MODULE_IMPORT) {
            assert(bind_module_files_import(files, instruction.arg1, *dependency));
            bound = true;
        }
    }
    assert(bound && module_files_bytecode(files) != module_files_bytecode(*dependency));
    clear_module_dependencies_error(&binding_error);
    clear_module_search_error(&search_error);
    clear_module_writer_error(&write_error);
    clear_module_compilation_error(&error);
    free_module_dependencies(bindings);
    free_module_search(search);
    free_module_imports(imports);
    FREE(utf8);
    assert(remove_fs_tree(dir, &fs));
    FREE(dir);
    clear_fs_error(&fs);
    *owner = compiled;
    return files;
}
