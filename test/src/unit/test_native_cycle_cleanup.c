/** @file test_native_cycle_cleanup.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact outer-host allocation/free audit through real VM native dispatch.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "../functional/native_destroy/layouts.h"
#include "lib/memory/alignment.h"
#include "lib/memory/allocate.h"
#include "model/module_native.h"
#include "model/native_library.h"
#include "model/native_services.h"
#include "test_macro.h"
#include "test_native_cycle_cleanup.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#    include "model/module_library_platform.h"
#else
#    include <dlfcn.h>
#endif

typedef struct {
    uintptr_t addresses[12], context;
    size_t sizes[12];
    bool released[12];
    size_t allocated, freed, bulk_begin, bulk_end;
    bool module, valid, in_bulk;
} audit_t;

/** No allocation, VM access or dereference of released values in the hook. */
static void observe(void *state,
                    bool module,
                    native_memory_event_t event,
                    const void *context,
                    const void *pointer,
                    size_t size) {
    audit_t *audit = state;
    if (!audit->context)
        audit->context = (uintptr_t)context;
    if (audit->module != module || audit->context != (uintptr_t)context) {
        audit->valid = false;
        return;
    }
    switch (event) {
        case NATIVE_MEMORY_ALLOCATE:
            if (!pointer || !size || audit->in_bulk || audit->bulk_end || audit->allocated == 12) {
                audit->valid = false;
                return;
            }
            for (size_t i = 0; i < audit->allocated; ++i)
                if (audit->addresses[i] == (uintptr_t)pointer)
                    audit->valid = false;
            audit->addresses[audit->allocated] = (uintptr_t)pointer;
            audit->sizes[audit->allocated++] = size;
            break;
        case NATIVE_MEMORY_FREE:
            if (!audit->in_bulk) {
                audit->valid = false;
                return;
            }
            for (size_t i = 0; i < audit->allocated; ++i)
                if (audit->addresses[i] == (uintptr_t)pointer && !audit->released[i]) {
                    audit->released[i] = true;
                    ++audit->freed;
                    return;
                }
            audit->valid = false;
            break;
        case NATIVE_MEMORY_BULK_BEGIN:
            if (audit->in_bulk || audit->bulk_begin++ || pointer)
                audit->valid = false;
            audit->in_bulk = true;
            break;
        case NATIVE_MEMORY_BULK_END:
            if (!audit->in_bulk || audit->bulk_end++ || pointer || audit->freed != audit->allocated)
                audit->valid = false;
            audit->in_bulk = false;
            break;
    }
}

static bool verify_audit(const audit_t *audit, size_t count, size_t bulk) {
    if (!audit->valid || audit->in_bulk || audit->allocated != count || audit->freed != count
        || audit->bulk_begin != bulk || audit->bulk_end != bulk)
        return false;
    const size_t alignment = _Alignof(memory_alignment_t);
    const size_t offset = (sizeof(native_shared_t) + alignment - 1) / alignment * alignment;
    const size_t expected[] = {offset + sizeof(g_cycle),
                               offset + sizeof(g_cycle),
                               offset + sizeof(g_cycle),
                               sizeof(g_leaf)};
    for (size_t i = 0; i < count; ++i)
        if (!audit->released[i] || audit->sizes[i] != expected[i % 4])
            return false;
    return true;
}

typedef struct {
    goat_module_adapter_v2 adapter;
    size_t resolutions, guards;
    bool allow;
} resolver_t;

/** This test resolver borrows only its own known fixture export. Host dispatch,
 * context allocation, typed result, failure handling and cleanup stay production code.
 */
static bool
resolve(void *state, uint32_t specialization, const char *symbol, module_native_entry_t *out) {
    resolver_t *resolver = state;
    ++resolver->resolutions;
    if (specialization != 1 || strcmp(symbol, "goat_fn_1_v2"))
        return false;
    *out = (module_native_entry_t){.adapter = resolver->adapter};
    return true;
}

static bool guard(void *state, uint32_t specialization) {
    resolver_t *resolver = state;
    ++resolver->guards;
    return specialization == 1 && resolver->allow;
}

static goat_module_adapter_v2 module_export(void *handle) {
    goat_module_adapter_v2 adapter = NULL;
#ifdef _WIN32
    void *symbol = module_windows_symbol_address(handle, "goat_fn_1_v2");
    if (symbol && !module_windows_image_range(handle, symbol, 1, true))
        return NULL;
#else
    void *symbol = dlsym(handle, "goat_fn_1_v2");
#endif
    _Static_assert(sizeof(adapter) == sizeof(symbol), "supported native function pointer size");
    memcpy(&adapter, &symbol, sizeof(adapter));
    return adapter;
}

static bool result_is(module_files_t *files, int64_t expected) {
    object_static_string_t key = {0};
    field_cell_t *cell = get_own_field_cell(module_file_scope(module_files_main(files)),
                                            get_static_string_object(&key, U"result"));
    return cell && is_integer_object(cell->object)
           && get_object_integer_value(cell->object).value == expected;
}

static bool run_case(native_library_t *library,
                     goat_module_adapter_v2 adapter,
                     bool module,
                     bool native,
                     unsigned mode) {
    size_t baseline = get_allocated_memory_size();
    char source[256];
    int written =
        mode == 4 ? snprintf(source, sizeof(source), "external f=func(n){return 1/(n-n);};f(4);")
                  : snprintf(source,
                             sizeof(source),
                             "external f=func(n){if(n==1)return 1/(n-1);return 42;};"
                             "var result=0;try{result=f(%u);}catch(e){"
                             "if(e==Exceptions.DIVISION_BY_ZERO)result=77;else result=99;}",
                             mode);
    ASSERT(written > 0 && (size_t)written < sizeof(source));
    module_source_t file = {.path = "cycle.goat",
                            .name = "cycle.goat",
                            .external = true,
                            .source = source,
                            .length = (size_t)written};
    module_sources_t sources = {.files = &file, .count = 1};
    module_compilation_t *compilation = NULL;
    module_compilation_error_t error = {0};
    ASSERT(compile_module_sources(&sources, &compilation, &error));
    process_t *process = create_process();
    module_files_t *files = NULL;
    ASSERT(create_module_files_from_snapshot(process,
                                             compilation->metadata,
                                             compilation->code,
                                             &files));
    bytecode_t *code = module_files_bytecode(files);
    ASSERT(code->function_count == 1 && code->functions[0].id == 1);
    resolver_t resolver = {.adapter = adapter, .allow = mode != 3};
    if (native && module) {
        const char variant_text[] =
            "{\"goatAbiVersion\":2,\"specializations\":[{\"functionId\":1,"
            "\"specializationId\":1,\"symbol\":\"goat_fn_1_v2\","
            "\"signature\":{\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\"],"
            "\"result\":\"integer\"},\"when\":{\"argumentTypes\":[\"integer\"]}}]}";
        yyjson_doc *variant = yyjson_read(variant_text, sizeof(variant_text) - 1, 0);
        ASSERT(variant);
        bool bound = bind_module_files_native(files,
                                              yyjson_doc_get_root(variant),
                                              true,
                                              resolve,
                                              &resolver,
                                              NULL);
        yyjson_doc_free(variant);
        ASSERT(bound && configure_module_native_entry_guard(files, guard));
    } else if (native) {
        native_function_descriptor_t *descriptor = create_native_function_descriptor(library, 1);
        ASSERT(descriptor);
        bool bound =
            bind_bytecode_native_function(code, code->functions[0].instruction, descriptor);
        release_native_function_descriptor(descriptor);
        ASSERT(bound);
    }

    audit_t audit = {.valid = true, .module = module};
    const native_memory_audit_t scope = {.state = &audit, .observe = observe};
    const native_memory_audit_t *previous = set_native_memory_test_audit(&scope);
    int status = run_module_file(process, module_files_main(files));
    set_native_memory_test_audit(previous); /* Restore even when the VM reports a terminal error. */

    thread_t *thread = process->main_thread;
    bool entered = native && !(module && mode == 3);
    bool terminal = entered && mode == 2, uncaught = mode == 4;
    bool ok = (terminal || uncaught ? status != 0 : status == 0)
              && thread->native_attempts == (size_t)entered
              && thread->native_successes == (size_t)(entered && mode == 0)
              && !thread->native_retries
              && (terminal   ? thread->native_status == GOAT_NATIVE_BAD_REQUEST
                  : uncaught ? thread->exception.value == get_exception_division_by_zero()
                             : result_is(files, mode == 1 ? 77 : 42))
              && verify_audit(&audit,
                              entered && (mode < 2 || uncaught) ? 12 : 0,
                              native && (entered || module) ? 1 : 0);
    if (native && module)
        ok &= resolver.resolutions == (size_t)entered && resolver.guards == (entered ? 2u : 1u);
    if (native) {
        size_t bytes = 0;
        for (size_t i = 0; i < audit.allocated; ++i)
            bytes += audit.sizes[i];
        printf("%s mode=%u attempts=%zu successes=%zu retries=%zu alloc=%zu free=%zu "
               "bulk=%zu/%zu bytes=%zu\n",
               module ? "module" : "legacy",
               mode,
               thread->native_attempts,
               thread->native_successes,
               thread->native_retries,
               audit.allocated,
               audit.freed,
               audit.bulk_begin,
               audit.bulk_end,
               bytes);
    }
    destroy_process(process);
    free_module_compilation(compilation);
    clear_module_compilation_error(&error);
    return ok && get_allocated_memory_size() == baseline;
}

bool test_native_cycle_cleanup(const char *provider) {
    size_t baseline = get_allocated_memory_size();
    native_library_result_t legacy = load_native_library(provider);
    ASSERT(legacy.status == NATIVE_LIBRARY_OK);
    char *diagnostic = NULL;
    void *handle = open_native_library_handle(provider, &diagnostic);
    FREE(diagnostic);
    ASSERT(handle);
    goat_module_adapter_v2 adapter = module_export(handle);
    ASSERT(adapter);
    bool ok = run_case(legacy.library, adapter, false, false, 0)
              && run_case(legacy.library, adapter, false, false, 1)
              && run_case(legacy.library, adapter, false, false, 4)
              && run_case(legacy.library, adapter, false, true, 0)
              && run_case(legacy.library, adapter, false, true, 1)
              && run_case(legacy.library, adapter, false, true, 2)
              && run_case(legacy.library, adapter, false, true, 4)
              && run_case(legacy.library, adapter, true, true, 0)
              && run_case(legacy.library, adapter, true, true, 1)
              && run_case(legacy.library, adapter, true, true, 2)
              && run_case(legacy.library, adapter, true, true, 3)
              && run_case(legacy.library, adapter, true, true, 4);
    close_native_library_handle(handle);
    destroy_native_library_result(&legacy);
    return ok && get_allocated_memory_size() == baseline;
}
