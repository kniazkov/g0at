/** @file test_native_pipeline.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercises analysis through generated adapters, including bytecode retry.
 */
#include "test_native_pipeline.h"

#include "analysis/analysis.h"
#include "analysis_test_support.h"
#include "cli/launcher.h"
#include "codegen/c_module_output.h"
#include "codegen/linker.h"
#include "codegen/native_pipeline.h"
#include "functional/native_abi/test_allocator.h"
#include "graph/expression.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "lib/threads/os_thread.h"
#include "model/builtin_function.h"
#include "model/context.h"
#include "model/native_library.h"
#include "model/object.h"
#include "model/process.h"
#include "model/thread.h"
#include "native_test_thread.h"
#include "test_macro.h"
#include "test_output.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

/** @brief Native calls, VM fallback, failures and thread execution must not patch the image. */
static int run_immutable(process_t *process, bytecode_t *code) {
    void *snapshot = ALLOC(code->buffer_size);
    memcpy(snapshot, code->buffer, code->buffer_size);
    int status = run(process, code);
    bool unchanged = !memcmp(snapshot, code->buffer, code->buffer_size);
    FREE(snapshot);
    return unchanged ? status : -1;
}

static const char *compiler;
static const char *invalid_compiler;
static const char *wrong_compiler;
static const char *program_path;
static native_prepare_status_t preparation;
static size_t omitted;

/** @brief Replacement children can share functions; emit each deferred body once. */
static void deferred(node_t *node, code_builder_t *code, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        instr_index_t index = get_function_bytecode_instruction(node);
        if (index != BAD_INSTR_INDEX
            && ((instruction_t *)code->instructions)[index - 1].arg1 == UINT32_MAX)
            generate_deferred_bytecode_from_node(node, code, data);
    }
    for (size_t i = 0; i < get_node_child_count(node); i++)
        deferred(get_node_child(node, i), code, data);
}

/** @brief Destroys the source graph before running any generated code. */
static bytecode_t *compile(const gchar_t *source, const char *command) {
    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    bytecode_t *result = NULL;
    if (root && !analyze(root, &memory, options, NULL)) {
        code_builder_t *code = create_code_builder();
        data_builder_t *data = create_data_builder();
        generate_bytecode_from_node(root, code, data);
        deferred(root, code, data);
        result = link_code_and_data(code, data);
        void *snapshot = ALLOC(result->buffer_size);
        memcpy(snapshot, result->buffer, result->buffer_size);
        native_prepare_result_t prepared = prepare_native_execution(root, result, command);
        if (memcmp(snapshot, result->buffer, result->buffer_size))
            prepared.status = NATIVE_PREPARE_BIND_ERROR;
        FREE(snapshot);
        preparation = prepared.status;
        omitted = prepared.omitted_specializations;
        if (command == compiler && preparation != NATIVE_PREPARE_READY && prepared.diagnostic)
            FPRINTF(stderr, "%s\n", prepared.diagnostic);
        destroy_native_prepare_result(&prepared);
        destroy_code_builder(code);
        destroy_data_builder(data);
    }
    destroy_options(options);
    destroy_arena(arena);
    return result;
}

static object_t *variable(process_t *proc, const gchar_t *name) {
    object_t *key = create_string_object(proc, (string_value_t){name, STRLEN(name), false});
    object_t *value = get_object_property(proc->main_thread->context->data, key);
    DECREF(key);
    return value;
}

static bool integer(process_t *proc, const gchar_t *name, int64_t value) {
    object_t *object = variable(proc, name);
    return object && is_integer_object(object) && get_object_integer_value(object).value == value;
}

static bool counters(process_t *proc, size_t attempts, size_t successes, size_t retries) {
    thread_t *thread = proc->main_thread;
    return thread->native_attempts == attempts && thread->native_successes == successes
           && thread->native_retries == retries && !thread->native_status
           && !thread->context->native_disabled && !thread->data_stack->size;
}

/* Deferred readers keep the storage inspected by the host observable to analysis. */
static bool dispatch(void) {
    bytecode_t *code = compile(U"const f=func(n){return n;};const g=func(a,b){return a-b;};"
                               U"const z=func(){return 42;};var a=f(7);var b=f(2.5);"
                               U"var c=g(8,0.5);var d=z();func(){a;b;c;d;};",
                               compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    /* A missing native binding must not silently pass through the original body. */
    for (size_t i = 0; i < code->instructions_count; i++)
        if (((instruction_t *)code->instructions)[i].opcode == FUNC)
            ((instruction_t *)
                 code->instructions)[((instruction_t *)code->instructions)[i - 1].arg1] =
                (instruction_t){.opcode = END};
    process_t *proc = create_process();
    ASSERT(!run_immutable(proc, code));
    ASSERT(integer(proc, U"a", 7) && integer(proc, U"d", 42));
    ASSERT(variable(proc, U"b") && is_real_object(variable(proc, U"b"))
           && get_object_real_value(variable(proc, U"b")).value == 2.5);
    ASSERT(variable(proc, U"c") && get_object_real_value(variable(proc, U"c")).value == 7.5);
    ASSERT(counters(proc, 4, 4, 0));
    free_bytecode(code);
    object_t *function = variable(proc, U"f");
    push_object_onto_stack(proc->main_thread->data_stack, create_integer_object(proc, 9));
    ASSERT(call_object(function, 1, NULL, proc->main_thread));
    object_t *result = pop_object_from_stack(proc->main_thread->data_stack);
    ASSERT(is_integer_object(result) && get_object_integer_value(result).value == 9);
    DECREF(result);
    ASSERT(counters(proc, 5, 5, 0));
    destroy_process(proc);
    return true;
}

/* A direct call supplies the scalar signature without relying on dynamic-call analysis.
 * Verify and exclude that warmup before measuring only the mixed operator path. */
static bool mixed_baseline;

static operation_result_t
mixed_reset_counters(object_t **arguments, uint16_t count, thread_t *thread) {
    (void)arguments;
    mixed_baseline = count == 0 && thread->native_attempts == 1 && thread->native_successes == 1
                     && thread->native_retries == 0 && !thread->native_status;
    thread->native_attempts = thread->native_successes = thread->native_retries = 0;
    return operation_success(get_null_object());
}

/** @brief Only the scalar helper has a complete native body. */
static const gchar_t mixed_source[] =
    U"const caller=func(a,b){if(arguments.length!=3||arguments[2]!=99)throw 1;return a+b;};"
    U"const helper=func(n){return n+1;};"
    U"var receiver={};"
    U"const handler=func(b){if(this!=receiver||arguments.length!=1||b!=40)throw 2;"
    U"var answer={};answer.value=helper(40);return answer;};"
    U"helper(0);resetNativeCounters();"
    U"receiver[\"+\"]=handler;var result=caller(receiver,40,99);"
    U"if(result.value!=41)throw 3;func(){result;receiver;};";

static bool mixed_operator_dispatch(void) {
    bytecode_t *code = compile(mixed_source, compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY && code->function_count == 4);
    const bytecode_function_t *caller = &code->functions[0];
    const bytecode_function_t *helper = &code->functions[1];
    const bytecode_function_t *handler = &code->functions[2];
    ASSERT(!get_bytecode_native_function(code, caller->instruction));
    ASSERT(!get_bytecode_native_function(code, handler->instruction));
    native_function_descriptor_t *helper_descriptor =
        get_bytecode_native_function(code, helper->instruction);
    ASSERT(helper_descriptor && get_native_function_entry_count(helper_descriptor) > 0);
    ASSERT(!get_native_function_continuation(helper_descriptor));
    process_t *proc = create_process();
    static builtin_function_object_t reset_storage;
    static const builtin_function_t reset_descriptor = {.name = U"resetNativeCounters",
                                                        .execute = mixed_reset_counters};
    object_t *key = create_string_object(proc, STATIC_STRING(U"resetNativeCounters"));
    ASSERT(create_object_property(proc->main_thread->context->data,
                                  key,
                                  get_builtin_function_object(&reset_storage, &reset_descriptor),
                                  true)
           == MSTAT_OK);
    DECREF(key);
    mixed_baseline = false;
    ASSERT(!run_immutable(proc, code) && mixed_baseline);
    ASSERT(variable(proc, U"result") && variable(proc, U"result") != variable(proc, U"receiver"));
    ASSERT(counters(proc, 1, 1, 0));
    destroy_process(proc);
    free_bytecode(code);
    return true;
}

static const gchar_t *const recursion_source =
    U"const f=func(n){if(n<=0)return 0;return f(n-1)+1;};"
    U"var hits=199;var extras=0;"
    U"var value=f(++hits,++extras);var small=f(3);func(){value;small;hits;extras;};";

static bool recursion(void) {
    bytecode_t *code = compile(recursion_source, compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    process_t *proc = create_process();
    ASSERT(!run_immutable(proc, code));
    ASSERT(integer(proc, U"value", 200) && integer(proc, U"small", 3) && integer(proc, U"hits", 200)
           && integer(proc, U"extras", 1));
    ASSERT(counters(proc, 2, 1, 1));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool mutual(void) {
    bytecode_t *code = compile(U"const a=func(n){if(n<=0)return 0;return b(n-1)+1;};"
                               U"const b=func(n){if(n<=0)return 0;return a(n-1)+1;};"
                               U"var value=a(150);var small=b(4);func(){value;small;};",
                               compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    process_t *proc = create_process();
    ASSERT(!run_immutable(proc, code));
    ASSERT(integer(proc, U"value", 150) && integer(proc, U"small", 4));
    ASSERT(counters(proc, 2, 1, 1));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool shallow_calls(void) {
    bytecode_t *code = compile(U"const f=func(n){if(n<=0)return 1;return f(n-1)+f(n-1);};"
                               U"var value=f(12);var small=f(2);func(){value;small;};",
                               compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    process_t *proc = create_process();
    ASSERT(!run_immutable(proc, code));
    ASSERT(integer(proc, U"value", 4096) && integer(proc, U"small", 4));
    ASSERT(counters(proc, 2, 2, 0));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static const goat_native_entry_v2_t *recursive_entry(bytecode_t *code) {
    for (size_t i = 0; i < code->instructions_count; i++) {
        const native_function_descriptor_t *descriptor = get_bytecode_native_function(code, i);
        if (descriptor)
            return get_native_function_entry(descriptor, 0);
    }
    return NULL;
}

typedef struct {
    const goat_native_entry_v2_t *entry;
    bool success;
} adapter_task_t;

static void *adapter_worker(void *data) {
    adapter_task_t *task = data;
    task->success = true;
    for (size_t i = 0; i < 100; i++) {
        goat_native_value_v2_t argument = {.type = GOAT_NATIVE_I64, .value.integer = 200};
        goat_native_value_v2_t result = {.type = 99, .reserved = 77, .value.integer = -123};
        goat_native_value_v2_t original = result;
        task->success &=
            test_invoke(task->entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, &argument, &result)
            == GOAT_NATIVE_RESOURCE_LIMIT;
        task->success &= !memcmp(&original, &result, sizeof(result));
        argument.value.integer = 3;
        task->success &=
            test_invoke(task->entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, &argument, &result)
            == GOAT_NATIVE_OK;
        task->success &=
            result.type == GOAT_NATIVE_I64 && !result.reserved && result.value.integer == 3;
    }
    return NULL;
}

static bool adapter_guards(void) {
    bytecode_t *code =
        compile(U"const f=func(n){if(n<=0)return 0;return f(n-1)+1;};var x=f(3);", compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    const goat_native_entry_v2_t *entry = recursive_entry(code);
    ASSERT(entry);
    adapter_task_t tasks[4];
    os_thread_t *threads[4];
    for (size_t i = 0; i < 4; i++) {
        tasks[i] = (adapter_task_t){.entry = entry};
        ASSERT(create_os_thread(&threads[i], adapter_worker, &tasks[i], 0) == OS_THREAD_OK);
    }
    for (size_t i = 0; i < 4; i++) {
        ASSERT(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        ASSERT(destroy_os_thread(threads[i]) == OS_THREAD_OK);
        ASSERT(tasks[i].success);
    }
    free_bytecode(code);
    return true;
}

typedef struct {
    bytecode_t *code;
    process_t *proc;
    bool success;
} stack_task_t;

static void *small_stack_worker(void *data) {
    stack_task_t *task = data;
    task->success = !native_stack_has_headroom() && !run_immutable(task->proc, task->code)
                    && integer(task->proc, U"x", 7) && counters(task->proc, 0, 0, 1);
    return NULL;
}

static bool small_stack(void) {
    bytecode_t *code = compile(U"const f=func(n){return n;};var x=f(7);func(){x;};", compiler);
    ASSERT(code && preparation == NATIVE_PREPARE_READY);
    stack_task_t task = {.code = code, .proc = create_process()};
    ASSERT(run_on_small_stack(small_stack_worker, &task));
    ASSERT(task.success);
    destroy_process(task.proc);
    free_bytecode(code);
    return true;
}

static bool failures(void) {
    const char *commands[] = {"goat-missing-compiler-7f01", invalid_compiler, wrong_compiler};
    const native_prepare_status_t statuses[] = {NATIVE_PREPARE_COMPILE_ERROR,
                                                NATIVE_PREPARE_LOAD_ERROR,
                                                NATIVE_PREPARE_BIND_ERROR};
    for (size_t i = 0; i < 3; i++) {
        bytecode_t *code =
            compile(U"const f=func(n){return n+1;};var x=f(7);func(){x;};", commands[i]);
        ASSERT(code && preparation == statuses[i] && !code->native_functions);
        process_t *proc = create_process();
        ASSERT(!run_immutable(proc, code) && integer(proc, U"x", 8) && counters(proc, 0, 0, 0));
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

static bool empty(void) {
    bytecode_t *code = compile(U"var x=7;", "goat-missing-compiler-7f01");
    ASSERT(code && preparation == NATIVE_PREPARE_EMPTY && !code->native_functions);
    free_bytecode(code);
    return true;
}

static bool large_frame(void) {
    string_builder_t source;
    init_string_builder(&source, 512);
    append_string(&source, U"const f=func(n){var x=n;");
    for (size_t i = 0; i < 80; i++)
        append_string(&source, U"x=x+n;");
    string_value_t text = append_string(&source, U"return x;};var value=f(1);func(){value;};");
    bytecode_t *code = compile(text.data, "goat-missing-compiler-7f01");
    FREE_STRING(text);
    ASSERT(code && preparation == NATIVE_PREPARE_EMPTY && omitted && !code->native_functions);
    process_t *proc = create_process();
    ASSERT(!run_immutable(proc, code) && integer(proc, U"value", 81));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool launcher(void) {
    options_t *options = create_options();
    options->input_file = create_path(program_path);
    options->native_execution = NATIVE_REQUIRED;
    int status = go(options);
    destroy_options(options);
    ASSERT(!status);
    return true;
}

/** @brief A mixed program emits the scalar helper without a driver for the VM body. */
static bool scalar_emission(void) {
    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(&memory, STATIC_STRING(mixed_source));
    ASSERT(root);
    options_t *options = create_options();
    ASSERT(!analyze(root, &memory, options, NULL));
    c_module_output_t output = generate_c_module(arena, create_c_module(arena, root));
    ASSERT(output.generated_count && output.source.data);
    ASSERT(STRSTR(output.source.data, U"/* Goat function: helper(n)"));
    ASSERT(STRSTR(output.source.data, U"goat_native_query_v2"));
    ASSERT(!STRSTR(output.source.data, U"/* Goat function: caller("));
    ASSERT(!STRSTR(output.source.data, U"/* Goat function: handler("));
    ASSERT(!STRSTR(output.source.data, U"goat_native_continuation_query"));
    ASSERT(!STRSTR(output.source.data, U"context->step"));
    ASSERT(!STRSTR(output.source.data, U"switch (pc)"));
    FREE_STRING(output.source);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

static bool reject_legacy_export(const gchar_t *source) {
    native_workspace_t *workspace = create_native_workspace();
    ASSERT(workspace);
    native_compile_result_t compiled = compile_native_library(source, compiler, workspace->library);
    ASSERT(compiled.status == NATIVE_COMPILE_OK);
    destroy_native_compile_result(&compiled);
    native_library_result_t loaded = load_native_library(workspace->library);
    ASSERT(loaded.status == NATIVE_LIBRARY_ABI_MISMATCH && !loaded.library);
    destroy_native_library_result(&loaded);
    destroy_native_workspace(workspace);
    return true;
}

/** @brief Reject function and data exports before querying either ABI. */
static bool reject_legacy_library(void) {
    static const gchar_t function_export[] =
        U"#include <stdlib.h>\n"
        U"#include \"native_abi.h\"\n"
        U"GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL "
        U"goat_native_query_v2(uint32_t version) { (void)version; abort(); }\n"
        U"GOAT_NATIVE_API const void *GOAT_NATIVE_CALL "
        U"goat_native_continuation_query(uint32_t version) { (void)version; abort(); }\n";
    static const gchar_t data_export[] =
        U"#include <stdlib.h>\n"
        U"#include \"native_abi.h\"\n"
        U"GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL "
        U"goat_native_query_v2(uint32_t version) { (void)version; abort(); }\n"
        U"GOAT_NATIVE_API const unsigned char goat_native_continuation_query[] = {1};\n";
    return reject_legacy_export(function_export) && reject_legacy_export(data_export);
}

bool test_native_pipeline(const char *command,
                          const char *invalid,
                          const char *wrong,
                          const char *program) {
    compiler = command;
    invalid_compiler = invalid;
    wrong_compiler = wrong;
    program_path = program;
    test_output_start("native pipeline");

    static const struct {
        const char *name;
        bool (*test)(void);
    } tests[] = {
        {"mixed program emits only scalar bodies", scalar_emission},
        {"reject legacy libraries before dispatch", reject_legacy_library},
        {"generated numeric dispatch after graph destruction", dispatch},
        {"VM caller and operator with a native scalar helper", mixed_operator_dispatch},
        {"depth retry preserves arguments and disables descendant native calls", recursion},
        {"mutual recursion retries once", mutual},
        {"many shallow calls remain native without retry", shallow_calls},
        {"adapter guards reset, preserve output and isolate threads", adapter_guards},
        {"small thread stack falls back before adapter entry", small_stack},
        {"compile, load and metadata failures preserve bytecode", failures},
        {"empty inventory never invokes compiler", empty},
        {"oversized scalar frame remains bytecode", large_frame},
        {"launcher integrates preparation and execution", launcher}};

    size_t passed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        size_t memory = get_allocated_memory_size();
        bool ok = tests[i].test();
        if (get_allocated_memory_size() != memory) {
            FPRINTF(stderr, "Allocation balance changed in %s\n", tests[i].name);
            ok = false;
        }
        test_output_case(ok, "%s", tests[i].name);
        passed += ok;
    }
    size_t failed = sizeof(tests) / sizeof(*tests) - passed;
    test_output_summary("Native pipeline", passed, failed);
    return !failed;
}
