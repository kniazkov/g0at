/** @file module_dispatch_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Production VM dispatch with controlled module-v1 adapters, without OS loading.
 */
/* Keep component checks and assertion setup active against Release libraries. */
#ifdef NDEBUG
#    undef NDEBUG
#endif

#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "analysis/native_builtin.h"
#include "builtins/registry.h"
#include "lib/files/binary_file.h"
#include "lib/files/file_system.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "lib/process/process_channel.h"
#include "model/module_native.h"
#include "model/native_library.h"
#include "model/native_services.h"
#include "vm/vm.h"

#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void test_module_dispatch_identity(void);

static atomic_uint calls;
static unsigned resolutions, cleanups;
static atomic_bool native_entered;
static os_mutex_t *block_mutex;
static os_condition_t *block_condition;
static bool fail_resolution;
static yyjson_val *actions, *specializations;

static uint32_t nested_output(const goat_module_context_v1 *context) {
    return goat_module_println_int(context, -37);
}

static uint32_t GOAT_MODULE_CALL effect_failure(const goat_module_context_v1 *context,
                                                uint32_t abi,
                                                uint32_t count,
                                                const goat_module_value_v1 *args,
                                                goat_module_value_v1 *result) {
    (void)result;
    assert(abi == GOAT_MODULE_ABI_VERSION && count == 1);
    ++calls;
    assert(context->services->allocate(context->state, 91));
    uint32_t status = nested_output(context);
    if (status != GOAT_MODULE_SUCCESS)
        return status;
    return args[0].payload == 41 ? GOAT_MODULE_PURE_RETRY : GOAT_MODULE_EXTERNAL_ERROR;
}

static uint32_t GOAT_MODULE_CALL first(const goat_module_context_v1 *context,
                                       uint32_t abi,
                                       uint32_t count,
                                       const goat_module_value_v1 *args,
                                       goat_module_value_v1 *result) {
    (void)context;
    assert(abi == GOAT_MODULE_ABI_VERSION && count);
    ++calls;
    *result = args[0];
    return GOAT_MODULE_SUCCESS;
}

static uint32_t GOAT_MODULE_CALL second(const goat_module_context_v1 *context,
                                        uint32_t abi,
                                        uint32_t count,
                                        const goat_module_value_v1 *args,
                                        goat_module_value_v1 *result) {
    (void)context;
    assert(abi == GOAT_MODULE_ABI_VERSION && count <= 2);
    ++calls;
    *result = count > 1 ? args[1] : (goat_module_value_v1){0};
    return GOAT_MODULE_SUCCESS;
}

/** Assert the actual vector, independently of the formal guard signature. */
static uint32_t GOAT_MODULE_CALL actual_vector(const goat_module_context_v1 *context,
                                               uint32_t abi,
                                               uint32_t count,
                                               const goat_module_value_v1 *args,
                                               goat_module_value_v1 *result) {
    (void)context;
    assert(abi == GOAT_MODULE_ABI_VERSION);
    assert(count == 0 || count == 1 || count == 4);
    if (count) {
        assert(args[0].tag == GOAT_MODULE_NULL && !args[0].payload && !args[0].reserved);
    }
    if (count == 4) {
        assert(args[1].tag == GOAT_MODULE_INTEGER && args[1].payload == 37);
        assert(args[2].tag == GOAT_MODULE_STRING);
        const goat_module_string_v1 *text = (const void *)(uintptr_t)args[2].payload;
        assert(text->length == 2 && text->data[0] == 'o' && text->data[1] == 'k');
        assert(args[3].tag == GOAT_MODULE_BOOLEAN && args[3].payload == 1);
    }
    ++calls;
    *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, count};
    return GOAT_MODULE_SUCCESS;
}

static uint32_t GOAT_MODULE_CALL sum(const goat_module_context_v1 *context,
                                     uint32_t abi,
                                     uint32_t count,
                                     const goat_module_value_v1 *args,
                                     goat_module_value_v1 *result) {
    (void)context;
    assert(abi == GOAT_MODULE_ABI_VERSION && count == 2);
    ++calls;
    result->tag = GOAT_MODULE_INTEGER;
    result->payload = args[0].payload + args[1].payload;
    return GOAT_MODULE_SUCCESS;
}

#define FIXED_ADAPTER(name, tag_value, reserved_value, payload_value, status_value)                \
    static uint32_t GOAT_MODULE_CALL name(const goat_module_context_v1 *context,                   \
                                          uint32_t abi,                                            \
                                          uint32_t count,                                          \
                                          const goat_module_value_v1 *args,                        \
                                          goat_module_value_v1 *result) {                          \
        (void)context;                                                                             \
        (void)count;                                                                               \
        (void)args;                                                                                \
        assert(abi == GOAT_MODULE_ABI_VERSION);                                                    \
        ++calls;                                                                                   \
        *result = (goat_module_value_v1){tag_value, reserved_value, payload_value};                \
        return status_value;                                                                       \
    }

FIXED_ADAPTER(negative, GOAT_MODULE_INTEGER, 0, (uint64_t)-100, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(positive, GOAT_MODULE_INTEGER, 0, 200, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(bad_tag, 99, 0, 0, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(bad_reserved, GOAT_MODULE_INTEGER, 1, 7, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(bad_bool, GOAT_MODULE_BOOLEAN, 0, 2, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(bad_char, GOAT_MODULE_CHARACTER, 0, 0xd800, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(bad_string, GOAT_MODULE_STRING, 0, 8, GOAT_MODULE_SUCCESS)
FIXED_ADAPTER(status_mismatch, GOAT_MODULE_INTEGER, 0, 7, GOAT_MODULE_TYPE_MISMATCH)
FIXED_ADAPTER(status_resource, GOAT_MODULE_INTEGER, 0, 7, GOAT_MODULE_RESOURCE_LIMIT)
FIXED_ADAPTER(status_pure_retry, GOAT_MODULE_INTEGER, 0, 7, GOAT_MODULE_PURE_RETRY)
FIXED_ADAPTER(status_unknown, GOAT_MODULE_INTEGER, 0, 7, UINT32_MAX)

static uint32_t GOAT_MODULE_CALL allocated_string(const goat_module_context_v1 *context,
                                                  uint32_t abi,
                                                  uint32_t count,
                                                  const goat_module_value_v1 *args,
                                                  goat_module_value_v1 *result) {
    (void)args;
    assert(abi == GOAT_MODULE_ABI_VERSION && !count);
    ++calls;
    goat_module_string_v1 *view = context->services->allocate(context->state, sizeof(*view));
    memset(view, 0, sizeof(*view));
    uint32_t *data = context->services->allocate(context->state, 3 * sizeof(*data));
    data[0] = 'A';
    data[1] = 0;
    data[2] = 0x1f600;
    view->data = data;
    view->length = 3;
    result->tag = GOAT_MODULE_STRING;
    result->payload = (uint64_t)(uintptr_t)view;
    return GOAT_MODULE_SUCCESS;
}

/** Native host-service calls, without any independent C/OS termination path. */
static uint32_t GOAT_MODULE_CALL native_exit(const goat_module_context_v1 *context,
                                             uint32_t abi,
                                             uint32_t count,
                                             const goat_module_value_v1 *args,
                                             goat_module_value_v1 *result) {
    (void)result;
    assert(abi == GOAT_MODULE_ABI_VERSION);
    ++calls;
    return goat_module_request_exit(context,
                                    count,
                                    count ? args[0].tag : 0,
                                    count ? (int64_t)args[0].payload : 0);
}

static uint32_t GOAT_MODULE_CALL native_exit_ignored(const goat_module_context_v1 *context,
                                                     uint32_t abi,
                                                     uint32_t count,
                                                     const goat_module_value_v1 *args,
                                                     goat_module_value_v1 *result) {
    (void)native_exit(context, abi, count, args, result);
    *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, 0};
    return GOAT_MODULE_SUCCESS;
}

FIXED_ADAPTER(forged_exception, GOAT_MODULE_INTEGER, 0, 0, GOAT_MODULE_HOST_EXCEPTION)

static uint32_t division_failure_inner(const goat_module_context_v1 *context) {
    goat_module_report_frame(context, 2);
    assert(context->services->allocate(context->state, 127));
    return GOAT_MODULE_DIVISION_BY_ZERO;
}

static uint32_t GOAT_MODULE_CALL division_failure(const goat_module_context_v1 *context,
                                                  uint32_t abi,
                                                  uint32_t count,
                                                  const goat_module_value_v1 *args,
                                                  goat_module_value_v1 *result) {
    (void)result;
    assert(abi == GOAT_MODULE_ABI_VERSION && count == 1);
    ++calls;
    if (args[0].payload == 266)
        return UINT32_MAX;
    if (args[0].payload == 267) {
        (void)goat_module_request_exit(context, 1, GOAT_MODULE_INTEGER, 7);
        return GOAT_MODULE_DIVISION_BY_ZERO;
    }
    uint32_t status = goat_module_println_int(context, -37);
    if (status != GOAT_MODULE_SUCCESS)
        return status;
    return division_failure_inner(context);
}

static uint32_t GOAT_MODULE_CALL native_loop(const goat_module_context_v1 *context,
                                             uint32_t abi,
                                             uint32_t count,
                                             const goat_module_value_v1 *args,
                                             goat_module_value_v1 *result) {
    (void)abi;
    (void)context;
    (void)count;
    (void)args;
    (void)result;
    atomic_store_explicit(&native_entered, true, memory_order_release);
    for (;;) { /* Deliberately noncooperative native code. */
    }
}

static uint32_t GOAT_MODULE_CALL native_block(const goat_module_context_v1 *context,
                                              uint32_t abi,
                                              uint32_t count,
                                              const goat_module_value_v1 *args,
                                              goat_module_value_v1 *result) {
    (void)abi;
    (void)context;
    (void)count;
    (void)args;
    (void)result;
    assert(lock_os_mutex(block_mutex) == OS_THREAD_OK);
    atomic_store_explicit(&native_entered, true, memory_order_release);
    for (;;)
        assert(wait_os_condition(block_condition, block_mutex) == OS_THREAD_OK);
}

static uint32_t GOAT_MODULE_CALL native_wait(const goat_module_context_v1 *context,
                                             uint32_t abi,
                                             uint32_t count,
                                             const goat_module_value_v1 *args,
                                             goat_module_value_v1 *result) {
    (void)abi;
    (void)context;
    (void)count;
    (void)args;
    while (!atomic_load_explicit(&native_entered, memory_order_acquire)) {
    }
    *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, 0};
    return GOAT_MODULE_SUCCESS;
}

static void GOAT_MODULE_CALL save_frame(void *state, uint32_t id) {
    *(uint32_t *)state = id;
}

/** The same slot supplies analysis metadata, the generated bridge and the host callback. */
static void check_service_registry(void) {
    size_t count;
    const native_service_info_t *entries = native_service_registry(&count);
    const native_service_info_t *service = NULL;
    for (size_t i = 0; i < count; ++i) {
        if (!strcmp(entries[i].field, "request_exit")) {
            assert(!service);
            service = &entries[i];
        }
    }
    assert(service && service->builtin == &builtin_exit);
    assert(service->effects == builtin_exit.effects && service->may_throw && !service->required);
    assert(!strcmp(service->result, "uint32_t"));
    assert(
        !strcmp(service->parameters, "(void *state, uint32_t count, uint32_t type, int64_t code)"));
    assert(!STRCMP(service->bridge, U"g_v1_exit"));
    native_memory_t memory = {0};
    goat_native_context_v2_t context = init_native_context(&memory);
    goat_native_services_v2_t table = *context.services;
    context.services = &table;
    table.struct_size = GOAT_NATIVE_MEMORY_SERVICES_SIZE;
    assert(goat_native_has_memory_services(&context));
    table.deallocate_all = NULL;
    assert(!goat_native_has_memory_services(&context));
}

/** Exact optional-prefix boundaries; no extension access with an old provider. */
static void exit_service_prefixes(void) {
    exit_request_t invalid = {.vm_local = true};
    submit_exit_request(&invalid, false, 7);
    submit_exit_request(&invalid, true, 7);
    assert(!invalid.accepted && invalid.error == EXIT_REQUEST_INVALID_ARGUMENT);
    exit_request_t initializing = {.vm_local = true, .initializing = true};
    submit_exit_request(&initializing, true, 7);
    submit_exit_request(&initializing, false, 256);
    assert(!initializing.accepted && initializing.error == EXIT_REQUEST_DURING_INITIALIZATION);
    exit_request_t accepted = {.vm_local = true};
    submit_exit_request(&accepted, true, 0);
    submit_exit_request(&accepted, false, 7);
    assert(accepted.accepted && accepted.code == 0 && accepted.error == EXIT_REQUEST_NONE);
    check_service_registry();
    goat_module_services_v1 module = {0};
    goat_module_context_v1 module_context = {&module, NULL};
    module.struct_size = GOAT_MODULE_SERVICES_SIZE;
    assert(goat_module_request_exit(&module_context, 1, GOAT_MODULE_INTEGER, 7)
           == GOAT_MODULE_ABI_MISMATCH);
    module.struct_size = GOAT_MODULE_EXIT_SERVICES_SIZE - 1;
    assert(goat_module_request_exit(&module_context, 1, GOAT_MODULE_INTEGER, 7)
           == GOAT_MODULE_ABI_MISMATCH);
    module.struct_size = GOAT_MODULE_EXIT_SERVICES_SIZE;
    assert(goat_module_request_exit(&module_context, 1, GOAT_MODULE_INTEGER, 7)
           == GOAT_MODULE_ABI_MISMATCH);
    goat_native_services_v2_t legacy = {0};
    goat_native_context_v2_t legacy_context = {&legacy, NULL};
    legacy.struct_size = GOAT_NATIVE_STRING_SERVICES_SIZE;
    assert(goat_native_request_exit(&legacy_context, 1, GOAT_NATIVE_I64, 7)
           == GOAT_NATIVE_ABI_MISMATCH);
    legacy.struct_size = GOAT_NATIVE_EXIT_SERVICES_SIZE - 1;
    assert(goat_native_request_exit(&legacy_context, 1, GOAT_NATIVE_I64, 7)
           == GOAT_NATIVE_ABI_MISMATCH);
    legacy.struct_size = GOAT_NATIVE_EXIT_SERVICES_SIZE;
    assert(goat_native_request_exit(&legacy_context, 1, GOAT_NATIVE_I64, 7)
           == GOAT_NATIVE_ABI_MISMATCH);
    /* Allocate physically short tables, so sanitizer runs would detect
       any read of the absent optional callback instead of just a bad call. */
    size_t module_prefix = offsetof(goat_module_services_v1, request_exit);
    size_t native_prefix = offsetof(goat_native_services_v2_t, request_exit);
    void *short_module = CALLOC(module_prefix), *short_native = CALLOC(native_prefix);
    ((goat_module_services_v1 *)short_module)->struct_size = module_prefix;
    ((goat_native_services_v2_t *)short_native)->struct_size = native_prefix;
    goat_module_context_v1 short_module_context = {short_module, NULL};
    goat_native_context_v2_t short_native_context = {short_native, NULL};
    assert(goat_module_request_exit(&short_module_context, 1, GOAT_MODULE_INTEGER, 7)
           == GOAT_MODULE_ABI_MISMATCH);
    assert(goat_native_request_exit(&short_native_context, 1, GOAT_NATIVE_I64, 7)
           == GOAT_NATIVE_ABI_MISMATCH);
    assert(goat_module_poll_stop(&short_module_context) == GOAT_MODULE_SUCCESS);
    assert(goat_native_poll_stop(&short_native_context) == GOAT_NATIVE_OK);
    _Static_assert(offsetof(goat_module_services_v1, poll_stop)
                       == offsetof(goat_module_services_v1, imports)
                              + sizeof(((goat_module_services_v1 *)0)->imports),
                   "Optional poll must follow the existing import slot");
    FREE(short_module);
    FREE(short_native);
    uint32_t reported = 0;
    module_context.state = legacy_context.state = &reported;
    module.report_frame = legacy.report_frame = save_frame;
    module.struct_size = GOAT_MODULE_FRAME_SERVICES_SIZE - 1;
    legacy.struct_size = GOAT_NATIVE_FRAME_SERVICES_SIZE - 1;
    goat_module_report_frame(&module_context, 1);
    goat_native_report_frame(&legacy_context, 2);
    assert(reported == 0);
    module.struct_size++;
    legacy.struct_size++;
    goat_module_report_frame(&module_context, 3);
    assert(reported == 3);
    goat_native_report_frame(&legacy_context, 4);
    assert(reported == 4);
    assert(goat_module_begin_effect(&module_context) == GOAT_MODULE_ABI_MISMATCH);
    assert(goat_native_begin_effect(&legacy_context) == GOAT_NATIVE_ABI_MISMATCH);
    module.struct_size = GOAT_MODULE_EFFECT_SERVICES_SIZE;
    legacy.struct_size = GOAT_NATIVE_EFFECT_SERVICES_SIZE;
    assert(goat_module_begin_effect(&module_context) == GOAT_MODULE_ABI_MISMATCH);
    assert(goat_native_begin_effect(&legacy_context) == GOAT_NATIVE_ABI_MISMATCH);
    assert(goat_module_println_int(&module_context, 0) == GOAT_MODULE_ABI_MISMATCH);
    assert(goat_native_println_int(&legacy_context, 0) == GOAT_NATIVE_ABI_MISMATCH);
    module.struct_size = GOAT_MODULE_PRINTLN_INT_SERVICES_SIZE;
    legacy.struct_size = GOAT_NATIVE_PRINTLN_INT_SERVICES_SIZE;
    assert(goat_module_println_int(&module_context, 0) == GOAT_MODULE_ABI_MISMATCH);
    assert(goat_native_println_int(&legacy_context, 0) == GOAT_NATIVE_ABI_MISMATCH);
    native_memory_t standalone = {0};
    legacy_context = init_native_context(&standalone);
    assert(goat_native_begin_effect(&legacy_context) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_request_exit(&legacy_context, 1, GOAT_NATIVE_I64, 7)
           == GOAT_NATIVE_BAD_REQUEST);
}

static goat_module_adapter_v2 lookup(const char *action) {
    struct {
        const char *name;
        goat_module_adapter_v2 adapter;
    } entries[] = {{"first", first},
                   {"second", second},
                   {"actual-vector", actual_vector},
                   {"sum", sum},
                   {"negative", negative},
                   {"positive", positive},
                   {"bad-tag", bad_tag},
                   {"bad-reserved", bad_reserved},
                   {"bad-bool", bad_bool},
                   {"bad-char", bad_char},
                   {"bad-string", bad_string},
                   {"status-mismatch", status_mismatch},
                   {"status-resource", status_resource},
                   {"status-pure-retry", status_pure_retry},
                   {"effect-failure", effect_failure},
                   {"status-unknown", status_unknown},
                   {"string", allocated_string},
                   {"exit", native_exit},
                   {"exit-ignored", native_exit_ignored},
                   {"exit-forged", forged_exception},
                   {"division-zero", division_failure},
                   {"loop", native_loop},
                   {"block", native_block},
                   {"wait", native_wait}};

    for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); ++i)
        if (!strcmp(action, entries[i].name))
            return entries[i].adapter;
    assert(false);
    return NULL;
}

static bool
resolve(void *state, uint32_t specialization_id, const char *symbol, module_native_entry_t *out) {
    assert(state == &resolutions);
    ++resolutions;
    if (fail_resolution)
        return false;
    size_t index, maximum;
    yyjson_val *spec;
    yyjson_arr_foreach(specializations, index, maximum, spec) {
        if (yyjson_get_uint(yyjson_obj_get(spec, "specializationId")) == specialization_id) {
            assert(!strcmp(symbol, yyjson_get_str(yyjson_obj_get(spec, "symbol"))));
            out->adapter = lookup(yyjson_get_str(yyjson_arr_get(actions, index)));
            return true;
        }
    }
    assert(false);
    return false;
}

static void cleanup(void *state) {
    assert(state == &resolutions);
    ++cleanups;
}

static void bind_legacy_entry(module_files_t *files, native_library_t *library) {
    native_function_descriptor_t *function = create_native_function_descriptor(library, 1);
    assert(function);
    bytecode_t *code = module_files_bytecode(files);
    bool bound = false;
    for (size_t i = 0; i < code->instructions_count; ++i) {
        if (code->instructions[i].opcode == FUNC) {
            bound = bind_bytecode_native_function(code, (instr_index_t)i, function);
            break;
        }
    }
    assert(bound);
    release_native_function_descriptor(function);
}

typedef struct {
    process_t *process;
    module_file_t *file;
    module_compilation_t *compilation;
} research_sibling_t;

static void *run_research_sibling(void *data) {
    research_sibling_t *sibling = data;
    (void)run_module_file(sibling->process, sibling->file);
    abort(); /* The research fixture parks in its own native activation. */
}

static void
start_research_sibling(const char *path, native_library_t *library, research_sibling_t *sibling) {
    module_sources_t *sources = NULL;
    module_files_t *files = NULL;
    assert(!module_sources_read(path, false, NULL, &sources, NULL));
    assert(compile_module_sources(sources, &sibling->compilation, NULL));
    sibling->process = create_process();
    assert(sibling->process);
    assert(create_module_files_from_snapshot(sibling->process,
                                             sibling->compilation->metadata,
                                             sibling->compilation->code,
                                             &files));
    sibling->file = module_files_main(files);
    const size_t main_file = module_file_id(sibling->file);
    assert(prepare_process_launch(sibling->process,
                                  module_files_identity(files),
                                  (uint32_t)main_file,
                                  sources->files[main_file].path));
    bind_legacy_entry(files, library);
    /* Module files borrow the bytecode. The sibling owns its compilation
       until OS-wide exit, just as the main host does during execution. */
    free_module_sources(sources);
    os_thread_t *worker = NULL;
    assert(create_os_thread(&worker, run_research_sibling, sibling, 0) == OS_THREAD_OK);
    /* OS-wide exit reclaims the worker; it is deliberately not joined. */
}

static void verify_neighbor_vm(process_t *peer) {
    char source[] = "external answer=40+2;";
    module_source_t input = {.path = "neighbor.goat",
                             .name = "neighbor.goat",
                             .source = source,
                             .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_error_t error = {0};
    module_compilation_t *compiled = NULL;
    assert(compile_module_sources(&sources, &compiled, &error));
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(peer, compiled->metadata, compiled->code, &files));
    module_file_t *entry = module_files_main(files);
    assert(prepare_process_launch(peer,
                                  module_files_identity(files),
                                  module_file_id(entry),
                                  "/native-exit/neighbor.goat"));
    assert(!process_stop_requested(peer) && run_module_file(peer, entry) == 0);
    object_static_string_t key = {0};
    object_t *answer =
        get_object_property(module_file_scope(entry), get_static_string_object(&key, U"answer"));
    assert(answer && get_object_integer_value(answer).value == 42);
    destroy_process(peer);
    free_module_compilation(compiled);
    clear_module_compilation_error(&error);
}

static os_thread_t *exit_lanes[2];
static unsigned exit_lane_count;

static os_thread_status_t track_exit_lane(os_thread_function_t fn, void *state) {
    assert(exit_lane_count < 2);
    return create_os_thread(&exit_lanes[exit_lane_count++], fn, state, 0);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--exit-prefixes")) {
        exit_service_prefixes();
        assert(!get_allocated_memory_size());
        puts("OK");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--identity")) {
        test_module_dispatch_identity();
        assert(!get_allocated_memory_size());
        puts("OK");
        return 0;
    }
    assert(create_os_mutex(&block_mutex) == OS_THREAD_OK);
    assert(create_os_condition(&block_condition) == OS_THREAD_OK);
    fs_error_t argument_error = {0};
    assert(fs_arguments(&argc, &argv, &argument_error));
    assert(argc == 4 || argc == 5);
    bool vm_local = argc == 5 && !strcmp(argv[4], "vm-local-exit");
    module_sources_t *sources = NULL;
    module_sources_error_t source_error = {0};
    module_compilation_t *compilation = NULL;
    module_compilation_error_t compile_error = {0};
    assert(!module_sources_read(argv[1], false, NULL, &sources, &source_error));
    if (!compile_module_sources(sources, &compilation, &compile_error)) {
        fprintf(stderr, "Compilation: %s\n", compile_error.message);
        return 2;
    }
    size_t config_size = 0;
    void *config_data = read_binary_file(argv[2], 1024 * 1024, &config_size);
    assert(config_data);
    yyjson_doc *configuration = yyjson_read(config_data, config_size, 0);
    FREE(config_data);
    assert(configuration);
    yyjson_val *root = yyjson_doc_get_root(configuration);
    specializations = yyjson_obj_get(root, "specializations");
    actions = yyjson_obj_get(root, "actions");
    fail_resolution = yyjson_get_bool(yyjson_obj_get(root, "resolverFailure"));
    process_t *process = create_process();
    if (vm_local) {
        process_execution_enter(process);
        // Track the prearmed workers for the allocator assertion below.
        exit_flush_platform_t platform = {.launch = track_exit_lane};
        assert(configure_native_vm_exit_platform(process, &platform));
        process_execution_leave(process);
    }
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(process,
                                             compilation->metadata,
                                             compilation->code,
                                             &files));
    size_t main_file = module_file_id(module_files_main(files));
    assert(prepare_process_launch(process,
                                  module_files_identity(files),
                                  (uint32_t)main_file,
                                  sources->files[main_file].path));
    const char *legacy_path = yyjson_get_str(yyjson_obj_get(root, "legacyLibrary"));
    native_library_result_t legacy = {0};
    if (legacy_path) {
        legacy = load_native_library(legacy_path);
        assert(legacy.status == NATIVE_LIBRARY_OK);
        bind_legacy_entry(files, legacy.library);
    }
    research_sibling_t sibling = {0};
    if (argc == 5 && !vm_local) {
        assert(legacy_path);
        start_research_sibling(argv[4], legacy.library, &sibling);
    }
    bool bound = !legacy_path && strcmp(argv[3], "off") && yyjson_arr_size(specializations);
    bool binding_failure = yyjson_get_bool(yyjson_obj_get(root, "bindingFailure"));
    if (bound) {
        yyjson_mut_doc *variant = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *object = yyjson_mut_obj(variant);
        yyjson_mut_doc_set_root(variant, object);
        yyjson_mut_obj_add_uint(variant, object, "goatAbiVersion", GOAT_MODULE_ABI_VERSION);
        yyjson_mut_obj_add_val(variant,
                               object,
                               "specializations",
                               yyjson_val_mut_copy(variant, specializations));
        yyjson_doc *immutable = yyjson_mut_doc_imut_copy(variant, NULL);
        assert(immutable);
        bool accepted = bind_module_files_native(files,
                                                 yyjson_doc_get_root(immutable),
                                                 !strcmp(argv[3], "required"),
                                                 resolve,
                                                 &resolutions,
                                                 cleanup);
        assert(accepted != binding_failure);
        bound = accepted;
        /* Dispatch must own metadata, not retain this short-lived input document. */
        yyjson_doc_free(immutable);
        yyjson_mut_doc_free(variant);
    }
    /* The independent VM already exists while the first adapter requests exit. */
    process_t *peer = vm_local ? create_process() : NULL;
    int result = binding_failure ? 0 : run_module_file(process, module_files_main(files));
    thread_t *thread = process->main_thread;
    size_t attempts = 0, successes = 0, retries = 0;
    do {
        attempts += thread->native_attempts;
        successes += thread->native_successes;
        retries += thread->native_retries;
        if (thread->exception.value) {
            string_value_t error = convert_object_to_string(thread->exception.value);
            fprintf_utf8(stderr, U"VM error: %s\n", error.data);
            FREE_STRING(error);
            if (vm_local) {
                const exception_trace_frame_t *origin =
                    exception_trace_frame(thread->exception.trace, 0);
                assert(origin && origin->native_entry && origin->file_id == main_file);
                string_value_t trace = format_exception_trace(process, thread->exception.trace);
                fprintf_utf8(stderr, U"NATIVE ORIGIN: %s\n", trace.data);
                FREE_STRING(trace);
            }
        }
        if (thread->native_diagnostic) {
            fprintf(stderr, "%s\n", thread->native_diagnostic);
            const exception_trace_frame_t *origin =
                exception_trace_frame(thread->exception.trace, 0);
            assert(origin && origin->native_entry);
            string_value_t trace = format_exception_trace(process, thread->exception.trace);
            fprintf_utf8(stderr, U"%s\n", trace.data);
            FREE_STRING(trace);
        }
        thread = thread->next;
    } while (thread != process->main_thread);
    fprintf(
        stderr,
        "METRICS "
        "{\"calls\":%u,\"resolutions\":%u,\"attempts\":%zu,\"successes\":%zu,\"retries\":%zu}\n",
        calls,
        resolutions,
        attempts,
        successes,
        retries);
    if (vm_local) {
        assert(attempts && !retries && !process->native_failed);
        if (process_stop_requested(process))
            assert(process_stop_code(process) == result);
        verify_neighbor_vm(peer);
        fputs("NEIGHBOR OK\n", stderr);
    }
    if (process->native_failed) {
        unsigned before_calls = calls, before_resolutions = resolutions;
        assert(run_module_file(process, module_files_main(files)) != 0);
        assert(calls == before_calls && resolutions == before_resolutions);
    }
    destroy_process(process);
    for (unsigned i = 0; i < exit_lane_count; ++i) {
        assert(join_os_thread(exit_lanes[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(exit_lanes[i]) == OS_THREAD_OK);
    }
    destroy_native_library_result(&legacy);
    assert(cleanups == (unsigned)bound);
    yyjson_doc_free(configuration);
    free_module_compilation(compilation);
    clear_module_compilation_error(&compile_error);
    free_module_sources(sources);
    clear_module_sources_error(&source_error);
    free_fs_arguments(argc, argv);
    assert(destroy_os_condition(block_condition) == OS_THREAD_OK);
    assert(destroy_os_mutex(block_mutex) == OS_THREAD_OK);
    assert(!get_allocated_memory_size());
    return result;
}
