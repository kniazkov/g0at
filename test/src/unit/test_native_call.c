/** @file test_native_call.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native selection, bytecode fallback and descriptor ownership through FUNC/CALL.
 */

#include "analysis/analysis.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "codegen/linker.h"
#include "functional/native_abi/test_allocator.h"
#include "lib/files/file_system.h"
#include "lib/strings/string_ext.h"
/* The metadata reader and public adapter ABI independently name their zero status.
 * This test joins both APIs; keep the metadata enum local to this translation unit. */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#include "vm/cold_child.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/process/process_registry.h"
#include "model/context.h"
#include "model/file_stream.h"
#include "model/function_code.h"
#include "model/module_files.h"
#include "model/native_library.h"
#include "model/object.h"
#include "model/process.h"
#include "model/process_control.h"
#include "model/thread.h"
#include "test_macro.h"
#include "test_native_call.h"
#include "test_output.h"
#include "vm/gc.h"
#include "vm/standalone_images.h"
#include "vm/vm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static native_library_t *library;

static void deferred(node_t *node, code_builder_t *code, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, code, data);
    for (size_t i = 0; i < get_node_child_count(node); i++)
        deferred(get_node_child(node, i), code, data);
}

/** @brief Releases every analysis arena before any VM execution. */
static bytecode_t *compile(const gchar_t *source) {
    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    bytecode_t *result = NULL;
    if (root && !analyze(root, &memory, options, NULL)) {
        code_builder_t *code = create_code_builder();
        data_builder_t *data = create_data_builder();
        generate_bytecode_from_node(root, code, data);
        deferred(root, code, data);
        result = link_code_and_data(code, data);
        destroy_code_builder(code);
        destroy_data_builder(data);
    }
    destroy_options(options);
    destroy_arena(arena);
    return result;
}

static instr_index_t function_instruction(const bytecode_t *code, size_t ordinal) {
    for (size_t i = 0; i < code->instructions_count; i++)
        if (((instruction_t *)code->instructions)[i].opcode == FUNC && !ordinal--)
            return i;
    return BAD_INSTR_INDEX;
}

static bool bind_function(bytecode_t *code, size_t ordinal, uint64_t id) {
    native_function_descriptor_t *function = create_native_function_descriptor(library, id);
    bool result =
        function
        && bind_bytecode_native_function(code, function_instruction(code, ordinal), function);
    release_native_function_descriptor(function);
    return result;
}

static int64_t calls(void) {
    const goat_native_entry_v2_t *entry = get_native_library_entry(library, 7);
    goat_native_value_v2_t value = {0};
    if (!entry || test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 0, NULL, &value))
        return -1;
    return value.value.integer;
}

static object_t *variable(process_t *proc, const gchar_t *name) {
    object_t *key = create_string_object(proc, (string_value_t){name, STRLEN(name), false});
    object_t *value = get_object_property(proc->main_thread->context->data, key);
    DECREF(key);
    return value;
}

static bool integer_variable(process_t *proc, const gchar_t *name, int64_t expected) {
    object_t *value = variable(proc, name);
    return value && is_integer_object(value) && get_object_integer_value(value).value == expected;
}

static bool metadata(void) {
    bytecode_t *code = compile(U"var f=func(n){return n;};var g=func(){return 42;};");
    ASSERT(code && !code->native_functions);
    instr_index_t instruction = function_instruction(code, 0);
    native_function_descriptor_t *function = create_native_function_descriptor(library, 1);
    ASSERT(!bind_bytecode_native_function(NULL, 0, function));
    ASSERT(!bind_bytecode_native_function(code, code->instructions_count, function));
    ASSERT(!bind_bytecode_native_function(code, instruction - 1, function));
    ASSERT(!bind_bytecode_native_function(code, function_instruction(code, 1), function));
    void *copy = ALLOC(code->buffer_size);
    memcpy(copy, code->buffer, code->buffer_size);
    ASSERT(bind_bytecode_native_function(code, instruction, function));
    ASSERT(bind_bytecode_native_function(code, instruction, function));
    release_native_function_descriptor(function);
    ASSERT(!memcmp(copy, code->buffer, code->buffer_size));
    ASSERT(get_bytecode_native_function(code, instruction) == function);
    ASSERT(!get_bytecode_native_function(code, code->instructions_count));
    /* A malformed internal slot must fail without leaking a partially retained
       image or descriptor. Never execute this intentionally inconsistent wrapper. */
    code->native_functions[instruction - 1] = retain_native_function_descriptor(function);
    size_t before = get_allocated_memory_size();
    ASSERT(!retain_standalone_bytecode(code));
    ASSERT(get_allocated_memory_size() == before);
    release_native_function_descriptor(code->native_functions[instruction - 1]);
    code->native_functions[instruction - 1] = NULL;
    ASSERT(bind_bytecode_native_function(code, instruction, NULL));
    ASSERT(!get_bytecode_native_function(code, instruction));
    FREE(copy);
    free_bytecode(code);
    return true;
}

static bool unproved_native_image(void) {
    bytecode_t *source = compile(U"var f=func(n){return n;};var result=f(11);");
    ASSERT(source && source->function_count == 1);
    instr_index_t instruction = source->functions[0].instruction;
    ASSERT(source->instructions[instruction].flags == FUNC_FLAG_PARENT_INDEPENDENT);
    unsigned char *legacy = ALLOC(source->buffer_size);
    memcpy(legacy, source->buffer, source->buffer_size);
    size_t offset =
        (const unsigned char *)source->instructions - (const unsigned char *)source->buffer;
    legacy[offset + instruction * sizeof(instruction_t) + 1] = 0;
    bytecode_t *code = decode_bytecode_image(legacy, source->buffer_size);
    FREE(legacy);
    free_bytecode(source);
    ASSERT(code && bind_function(code, 0, 1));
    process_t *proc = create_process();
    int64_t before = calls();
    ASSERT(!run(proc, code) && calls() == before + 1);
    ASSERT(integer_variable(proc, U"result", 11));
    // Native descriptor binding is not evidence about the source body.
    ASSERT(!object_function_has_parent_independence(variable(proc, U"f")));
    destroy_process(proc);
    free_bytecode(code);
    return true;
}

/** @brief All six contracts accept only their concrete slot set; direct ABI calls also
 * reject malformed payloads without publishing a result. */
static bool nullable_direct(void) {
    const goat_native_string_view_v2_t empty = {NULL, 0};
    const goat_native_string_view_v2_t malformed_string = {NULL, 1};
    const goat_native_value_v2_t present[] = {
        {.type = GOAT_NATIVE_I64, .value.integer = 7},
        {.type = GOAT_NATIVE_F64, .value.real = 2.5},
        {.type = GOAT_NATIVE_I64, .value.integer = 9007199254740993LL},
        {.type = GOAT_NATIVE_BOOL, .value.boolean = 1},
        {.type = GOAT_NATIVE_CHAR, .value.character = 'A'},
        {.type = GOAT_NATIVE_STRING, .value.string = &empty},
    };
    const uint32_t contracts[] = {
        GOAT_NATIVE_NULLABLE_I64,
        GOAT_NATIVE_NULLABLE_F64,
        GOAT_NATIVE_NULLABLE_NUMERIC,
        GOAT_NATIVE_NULLABLE_BOOL,
        GOAT_NATIVE_NULLABLE_CHAR,
        GOAT_NATIVE_NULLABLE_STRING,
    };
    const goat_native_value_v2_t absent = {.type = GOAT_NATIVE_NULL};
    const goat_native_value_v2_t sentinel = {.type = GOAT_NATIVE_I64, .value.integer = -71};
    int64_t before = calls();
    for (size_t i = 0; i < sizeof(contracts) / sizeof(*contracts); ++i) {
        const goat_native_entry_v2_t *entry = get_native_library_entry(library, 12 + i);
        ASSERT(entry && entry->return_type == contracts[i]
               && entry->parameter_types[0] == contracts[i]);
        for (uint32_t tag = 0; tag <= GOAT_NATIVE_NULLABLE_STRING + 1; ++tag) {
            bool expected = tag == GOAT_NATIVE_NULL || tag == present[i].type
                            || (i == 2 && tag == GOAT_NATIVE_F64);
            ASSERT(goat_native_contract_accepts(contracts[i], tag) == expected);
        }
        goat_native_value_v2_t result = sentinel;
        ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, &absent, &result)
               == GOAT_NATIVE_OK);
        ASSERT(result.type == GOAT_NATIVE_NULL && goat_native_value_valid(&result));
        ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, present + i, &result)
               == GOAT_NATIVE_OK);
        ASSERT(result.type == present[i].type && goat_native_value_valid(&result));
        switch (result.type) {
            case GOAT_NATIVE_I64:
                ASSERT(result.value.integer == present[i].value.integer);
                break;
            case GOAT_NATIVE_F64:
                ASSERT(result.value.real == 2.5);
                break;
            case GOAT_NATIVE_BOOL:
                ASSERT(result.value.boolean == 1);
                break;
            case GOAT_NATIVE_CHAR:
                ASSERT(result.value.character == 'A');
                break;
            case GOAT_NATIVE_STRING:
                ASSERT(result.value.string == &empty);
                break;
            default:
                return false;
        }
        const goat_native_value_v2_t invalid[] = {
            {.type = GOAT_NATIVE_NULL, .reserved = 1},
            {.type = GOAT_NATIVE_NULL, .value.integer = 1},
            {.type = contracts[i]},
        };
        for (size_t j = 0; j < sizeof(invalid) / sizeof(*invalid); ++j) {
            result = sentinel;
            ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, invalid + j, &result)
                   != GOAT_NATIVE_OK);
            ASSERT(result.type == sentinel.type && result.value.integer == -71);
        }
        if (i == 3 || i == 5) {
            goat_native_value_v2_t bad =
                i == 3 ? (goat_native_value_v2_t){.type = GOAT_NATIVE_BOOL, .value.boolean = 2}
                       : (goat_native_value_v2_t){.type = GOAT_NATIVE_STRING,
                                                  .value.string = &malformed_string};
            ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, &bad, &result)
                   == GOAT_NATIVE_BAD_REQUEST);
            ASSERT(result.type == sentinel.type && result.value.integer == -71);
        }
        if (i == 2) {
            ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 1, present + 1, &result)
                   == GOAT_NATIVE_OK);
            ASSERT(result.type == GOAT_NATIVE_F64 && result.value.real == 2.5);
        }
    }
    ASSERT(calls() == before + 13);
    return true;
}

/** @brief The same unoptimized bytecode is the oracle before manual legacy binding. */
static bool nullable_vm(void) {
    const gchar_t *source =
        U"var i=func(x){return x;};var r=func(x){return x;};var n=func(x){return x;};"
        U"var b=func(x){return x;};var c=func(x){return x;};var s=func(x){return x;};"
        U"var a=func(x){return x;};"
        U"var iv=i(7);var rv=r(2.5);var ni=n(9007199254740993);var nr=n(2.5);"
        U"var bv=b(true);var cv=c('A');var sv=s(\"\");"
        U"var iz=i(null);var rz=r(null);var nz=n(null);var bz=b(null);var cz=c(null);"
        U"var sz=s(null);var mismatch=i(true);var ambiguous=a(null);var concrete=a(7);"
        U"var unique=a(2.5);";
    for (unsigned native = 0; native < 2; ++native) {
        bytecode_t *code = compile(source);
        ASSERT(code);
        if (native)
            for (size_t id = 0; id < 7; ++id)
                ASSERT(bind_function(code, id, 10 + id));
        process_t *proc = create_process();
        int64_t before = calls();
        ASSERT(!run(proc, code));
        ASSERT(calls() == before + 14 * native);
        ASSERT(proc->main_thread->native_attempts == 14 * native
               && proc->main_thread->native_successes == 14 * native
               && !proc->main_thread->native_retries);
        ASSERT(integer_variable(proc, U"iv", 7) && integer_variable(proc, U"ni", 9007199254740993LL)
               && integer_variable(proc, U"concrete", 7));
        const gchar_t *const real_names[] = {U"rv", U"nr", U"unique"};
        for (size_t i = 0; i < 3; ++i) {
            object_t *value = variable(proc, real_names[i]);
            ASSERT(is_real_object(value) && get_object_real_value(value).value == 2.5);
        }
        ASSERT(variable(proc, U"bv") == get_boolean_object(true)
               && variable(proc, U"mismatch") == get_boolean_object(true));
        object_t *character = variable(proc, U"cv");
        ASSERT(is_character_object(character) && get_object_integer_value(character).value == 'A');
        object_t *string = variable(proc, U"sv");
        ASSERT(string && string->vtbl->type == TYPE_STRING
               && convert_object_to_string(string).length == 0);
        const gchar_t *const null_names[] =
            {U"iz", U"rz", U"nz", U"bz", U"cz", U"sz", U"ambiguous"};
        for (size_t i = 0; i < sizeof(null_names) / sizeof(*null_names); ++i)
            ASSERT(variable(proc, null_names[i]) == get_null_object());
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

static bool nullable_failure_terminal(void) {
    for (unsigned mode = 0; mode < 7; ++mode) {
        gchar_t source[160];
        SNPRINTF(source,
                 160,
                 U"var f=func(n){throw 123;};var caught=false;"
                 U"try{f(%u);}catch(e){caught=true;}",
                 mode);
        bytecode_t *code = compile(source);
        ASSERT(code && bind_function(code, 0, mode < 5 ? 17 : mode + 13));
        process_t *proc = create_process();
        int64_t before = calls();
        ASSERT(run(proc, code) != 0 && calls() == before + 1);
        thread_t *thread = proc->main_thread;
        ASSERT(thread->native_attempts == 1 && !thread->native_successes
               && !thread->native_retries);
        ASSERT(thread->native_status
               == (mode == 4 ? GOAT_NATIVE_EXTERNAL_ERROR : GOAT_NATIVE_BAD_REQUEST));
        ASSERT(!thread->exception.value);
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

static bool exact_types(void) {
    bytecode_t *code =
        compile(U"var f=func(n){return n;};var g=func(a,b){return a-b;};"
                U"var z=func(){return 42;};var a=f(10);var b=f(11);var c=f(10.0);"
                U"var d=g(7,0.5);var e=g(0.5,7);var q=z();var h=g(7,2);var j=g(7.0,2.0);");
    ASSERT(code && bind_function(code, 0, 1) && bind_function(code, 1, 2)
           && bind_function(code, 2, 3));
    int64_t before = calls();
    process_t *proc = create_process();
    context_t *initial = proc->main_thread->context;
    ASSERT(!run(proc, code));
    ASSERT(calls() == before + 6);
    ASSERT(proc->main_thread->context == initial && !proc->main_thread->data_stack->size);
    ASSERT(object_function_has_parent_independence(variable(proc, U"f")));
    ASSERT(object_function_has_parent_independence(variable(proc, U"g")));
    ASSERT(object_function_has_parent_independence(variable(proc, U"z")));
    ASSERT(integer_variable(proc, U"a", 10) && integer_variable(proc, U"b", 11));
    ASSERT(is_real_object(variable(proc, U"c"))
           && get_object_real_value(variable(proc, U"c")).value == 10);
    ASSERT(get_object_real_value(variable(proc, U"d")).value == 6.5);
    ASSERT(get_object_real_value(variable(proc, U"e")).value == -6.5);
    ASSERT(integer_variable(proc, U"q", 42) && integer_variable(proc, U"h", 5));
    ASSERT(is_real_object(variable(proc, U"j"))
           && get_object_real_value(variable(proc, U"j")).value == 5);
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool fallback(void) {
    bytecode_t *code = compile(U"var f=func(n){return n;};var a=f();var b=f(true);"
                               U"var c=f(\"text\");var d=f({});var e=f(10.0);var q=f(10);"
                               U"var plain=func(n){return n+1;};var r=plain(4);");
    ASSERT(code && bind_function(code, 0, 5));
    int64_t before = calls();
    process_t *proc = create_process();
    ASSERT(!run(proc, code) && calls() == before + 1);
    ASSERT(variable(proc, U"a") == get_null_object());
    ASSERT(variable(proc, U"b") == get_boolean_object(true));
    ASSERT(variable(proc, U"c")->vtbl->type == TYPE_STRING);
    ASSERT(variable(proc, U"d")->vtbl->type == TYPE_USER_DEFINED_OBJECT);
    ASSERT(is_real_object(variable(proc, U"e")));
    ASSERT(integer_variable(proc, U"q", 10) && integer_variable(proc, U"r", 5));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool actual_argument_transport(void) {
    bytecode_t *code = compile(U"var f=func(n){return n;};"
                               U"var a=f(17,2.5,true,'x',\"ok\",null);"
                               U"var b=f(23,{});var c=f(29,func(){return 1;});"
                               U"var d=f();");
    ASSERT(code && bind_function(code, 0, 8));
    int64_t before = calls();
    process_t *proc = create_process();
    ASSERT(!run(proc, code) && calls() == before + 1);
    ASSERT(proc->main_thread->native_attempts == 1 && proc->main_thread->native_successes == 1);
    ASSERT(integer_variable(proc, U"a", 17) && integer_variable(proc, U"b", 23)
           && integer_variable(proc, U"c", 29) && variable(proc, U"d") == get_null_object());
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool evaluation_and_identity(void) {
    bytecode_t *code =
        compile(U"var trace=0;var tick=func(n){trace=trace*10+n;return n;};"
                U"var f=func(n){return n;};var alias=f;"
                U"var a=alias(tick(1),tick(2));var first=trace;trace=0;"
                U"var b=alias(true,tick(3));var second=trace;"
                U"f=func(n){return n+100;};var c=f(1);var d=alias(2);"
                U"var print=alias;var e=print(3);var z=func(){return 42;};var q=z(tick(4));"
                U"var builtin_result=abs(-3);");
    ASSERT(code && bind_function(code, 1, 1) && bind_function(code, 3, 3));
    int64_t before = calls();
    process_t *proc = create_process();
    ASSERT(!run(proc, code) && calls() == before + 4);
    ASSERT(!object_function_has_parent_independence(variable(proc, U"tick")));
    ASSERT(object_function_has_parent_independence(variable(proc, U"alias")));
    ASSERT(object_function_has_parent_independence(variable(proc, U"f")));
    ASSERT(object_function_has_parent_independence(variable(proc, U"print")));
    ASSERT(!object_function_has_parent_independence(variable(proc, U"abs")));
    ASSERT(integer_variable(proc, U"first", 12) && integer_variable(proc, U"second", 3));
    ASSERT(integer_variable(proc, U"trace", 34));
    ASSERT(integer_variable(proc, U"a", 1) && variable(proc, U"b") == get_boolean_object(true));
    ASSERT(integer_variable(proc, U"c", 101) && integer_variable(proc, U"d", 2));
    ASSERT(integer_variable(proc, U"e", 3) && integer_variable(proc, U"q", 42));
    ASSERT(integer_variable(proc, U"builtin_result", 3));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool native_without_context(void) {
    bytecode_t *code = compile(U"var f=func(n){return n;};");
    ASSERT(code && bind_function(code, 0, 1));
    process_t *proc = create_process();
    ASSERT(!run(proc, code));
    object_t *function = variable(proc, U"f");
    /* Function keeps its descriptor after bytecode metadata has been destroyed. */
    free_bytecode(code);
    thread_t *thread = proc->main_thread;
    context_t *context = thread->context;
    double reals[] = {-0.0, 0.0, 10.0, 0x1p63, INFINITY, -INFINITY, NAN, 0x1p-1074};
    int64_t integers[] = {0, -1, INT64_MIN, INT64_MAX, INT64_C(9007199254740993)};
    int64_t before = calls();
    for (size_t i = 0; i < 13; i++) {
        object_t *arg = i < 8 ? create_real_number_object(proc, reals[i])
                              : create_integer_object(proc, integers[i - 8]);
        push_object_onto_stack(thread->data_stack, create_integer_object(proc, 73));
        push_object_onto_stack(thread->data_stack, arg);
        push_object_onto_stack(thread->data_stack,
                               create_string_object(proc, STATIC_STRING(U"ignored")));
        thread->instr_id = 123;
        ASSERT(call_object(function, 2, NULL, thread));
        ASSERT(thread->context == context && thread->instr_id == 124
               && thread->data_stack->size == 2);
        object_t *result = pop_object_from_stack(thread->data_stack);
        if (i < 8) {
            ASSERT(is_real_object(result));
            double real = get_object_real_value(result).value;
            ASSERT(isnan(reals[i]) ? isnan(real)
                                   : real == reals[i] && !!signbit(real) == !!signbit(reals[i]));
        } else {
            ASSERT(is_integer_object(result)
                   && get_object_integer_value(result).value == integers[i - 8]);
        }
        DECREF(result);
        result = pop_object_from_stack(thread->data_stack);
        ASSERT(get_object_integer_value(result).value == 73);
        DECREF(result);
    }
    ASSERT(calls() == before + 13);
    destroy_process(proc);
    return true;
}

static bool backend_failures(void) {
    for (unsigned mode = 0; mode <= 8; mode++) {
        gchar_t source[240];
        SNPRINTF(source,
                 240,
                 U"var f=func(n){throw 123;};var caught=false;"
                 U"try {f(%u);} catch(e){caught=true;}",
                 mode);
        bytecode_t *code = compile(source);
        ASSERT(code && bind_function(code, 0, 4));
        process_t *proc = create_process();
        int64_t before = calls();
        ASSERT(run(proc, code) != 0 && calls() == before + 1);
        thread_t *thread = proc->main_thread;
        ASSERT(!thread->exception.value);
        ASSERT(exception_trace_size(thread->exception.trace) >= 2);
        const exception_trace_frame_t *origin = exception_trace_frame(thread->exception.trace, 0);
        const exception_trace_frame_t *caller = exception_trace_frame(thread->exception.trace, 1);
        ASSERT(origin && origin->module == proc->module && origin->file_id == 0);
        ASSERT(origin->instruction == code->functions[0].body && origin->native_entry);
        ASSERT(caller && caller->module == thread->context->module && !caller->native_entry);
        ASSERT(caller->instruction == thread->context->instruction);
        ASSERT(code->instructions[caller->instruction].opcode == CALL);
        context_t *handler = thread->context;
        while (handler && handler->control_flow != FLOW_THROW)
            handler = handler->previous;
        ASSERT(handler);
        uint32_t expected = mode == 8                ? 99
                            : mode == 0 || mode >= 6 ? GOAT_NATIVE_BAD_REQUEST
                                                     : mode;
        ASSERT(thread->native_status == expected);
        ASSERT(thread->data_stack->size == 1);
        ASSERT(get_object_integer_value(peek_object_from_stack(thread->data_stack, 0)).value
               == mode);
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

/** @brief Exercise the real adapter boundary with invalid IDs and excessive recursion. */
static bool reported_frames(void) {
    for (unsigned mode = 9; mode <= 10; ++mode) {
        gchar_t source[256];
        SNPRINTF(source,
                 256,
                 U"var f=func(n){throw 42;};var inner=func(){return 1;};"
                 U"var middle=func(){return 2;};f(%u);",
                 mode);
        bytecode_t *code = compile(source);
        ASSERT(code && code->function_count == 3 && bind_function(code, 0, 4));
        process_t *proc = create_process();
        ASSERT(run(proc, code) != 0);
        thread_t *thread = proc->main_thread;
        ASSERT(thread->native_attempts == 1 && !thread->native_retries);
        ASSERT(thread->native_status == (mode == 9 ? GOAT_NATIVE_BAD_REQUEST : GOAT_NATIVE_OK));
        ASSERT(thread->exception.value == (mode == 9 ? NULL : get_exception_invalid_argument()));
        const exception_trace_t *trace = thread->exception.trace;
        /* One unknown nonzero ID consumes a slot but produces no frame. */
        for (size_t i = 0; i < 32; ++i) {
            const exception_trace_frame_t *frame = exception_trace_frame(trace, i);
            size_t ordinal = i == 0 ? 1 : i == 31 ? 0 : 2;
            ASSERT(frame && frame->native_entry && frame->module == proc->module);
            ASSERT(frame->instruction == code->functions[ordinal].body);
        }
        ASSERT(exception_trace_frame(trace, 32) && !exception_trace_frame(trace, 32)->native_entry);
        free_bytecode(code);
        destroy_process(proc);
    }
    bytecode_t *code = compile(U"var f=func(n){throw 42;};var caught=0;"
                               U"try {f(10);} catch(e){caught=1;}");
    ASSERT(code && bind_function(code, 0, 4));
    process_t *proc = create_process();
    ASSERT(!run(proc, code) && integer_variable(proc, U"caught", 1));
    ASSERT(proc->main_thread->native_attempts == 1 && !proc->main_thread->native_retries);
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

/** @brief Native origins use the callee identity, never the caller's equal file index. */
static bool foreign_native_origin(void) {
    bytecode_t *code = compile(U"var f=func(n){throw 123;};");
    ASSERT(code && bind_function(code, 0, 4));
    instr_index_t body = code->functions[0].body;
    process_t *proc = create_process();
    ASSERT(!run(proc, code));
    object_t *function = variable(proc, U"f");
    module_t *foreign = create_module_identity();
    function_access_t *access = get_function_access(function);
    clear_function_access(access, true);
    init_function_access_in_file(access, foreign, 7);
    thread_t *thread = proc->main_thread;
    thread->context->access.file_id = 7;
    thread->context->instruction = 123;
    push_object_onto_stack(thread->data_stack, create_integer_object(proc, 0));
    int64_t before = calls();
    ASSERT(!call_object(function, 1, NULL, thread) && calls() == before + 1);
    ASSERT(!thread->exception.value && thread->native_status == GOAT_NATIVE_BAD_REQUEST);
    const exception_trace_t *trace = retain_exception_trace(thread->exception.trace);
    const exception_trace_frame_t *origin = exception_trace_frame(trace, 0);
    const exception_trace_frame_t *caller = exception_trace_frame(trace, 1);
    ASSERT(origin && origin->module == foreign && origin->file_id == 7);
    ASSERT(origin->instruction == body);
    ASSERT(caller && caller->module == proc->module && caller->module != foreign);
    ASSERT(caller->file_id == 7 && caller->instruction == 123);
    free_bytecode(code);
    destroy_process(proc);
    release_module_identity(foreign);
    /* Trace owns its identities and instruction numbers after process/image teardown. */
    ASSERT(exception_trace_frame(trace, 0)->instruction == body);
    release_exception_trace(trace);
    return true;
}

/** @brief Recursive frames survive scratch reuse, VM teardown and module release. */
static bool nested_native_origin(void) {
    process_t *proc = create_process();
    module_t *inner = create_module_identity();
    module_t *outer = create_module_identity();
    context_t *caller = proc->main_thread->context;
    caller->access.file_id = 7;
    caller->instruction = 123;
    native_trace_entry_t entries[] = {{inner, 7, 11}, {inner, 7, 11}, {outer, 7, 22}};
    const exception_trace_t *trace = capture_native_exception_chain(caller, entries, 3);
    entries[0] = (native_trace_entry_t){0};
    caller->instruction = 456;
    module_t *vm = proc->module;
    release_module_identity(inner);
    release_module_identity(outer);
    destroy_process(proc);
    ASSERT(exception_trace_size(trace) == 4);
    for (size_t i = 0; i < 4; ++i) {
        const exception_trace_frame_t *frame = exception_trace_frame(trace, i);
        ASSERT(frame && frame->file_id == 7 && frame->native_entry == (i < 3));
        ASSERT(frame->module == (i < 2 ? inner : i == 2 ? outer : vm));
        ASSERT(frame->instruction == (i < 2 ? 11 : i == 2 ? 22 : 123));
    }
    release_exception_trace(trace);
    return true;
}

/** @brief Native failure text is resolved solely from checked compiled module data. */
static bool mapped_native_origin(void) {
    char source[] =
        "external f=func(n){\n    throw 123;\n};\nf(0);\nexternal outer=func(n){return f(n);};";
    module_source_t file = {.path = "/private/build-machine/math.goat",
                            .name = "math.goat",
                            .external = true,
                            .source = source,
                            .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &file, .count = 1};
    module_compilation_t *compilation = NULL;
    module_compilation_error_t error = {0};
    ASSERT(compile_module_sources(&sources, &compilation, &error));
    process_t *proc = create_process();
    module_files_t *files = NULL;
    ASSERT(
        create_module_files_from_snapshot(proc, compilation->metadata, compilation->code, &files));
    const bytecode_t *image = module_files_bytecode(files);
    ASSERT(image->function_count == 2);
    module_t *module = module_files_identity(files);
    const native_trace_entry_t entries[] = {{module, 0, image->functions[0].body},
                                            {module, 0, image->functions[1].body}};
    const exception_trace_t *chain = capture_native_exception_chain(NULL, entries, 2);
    string_value_t formatted = format_exception_trace(proc, chain);
    const gchar_t *inner = STRSTR(formatted.data, U"f [native entry]");
    const gchar_t *outer = STRSTR(formatted.data, U"outer [native entry]");
    ASSERT(inner && outer && inner < outer);
    FREE_STRING(formatted);
    release_exception_trace(chain);
    ASSERT(bind_function(module_files_bytecode(files), 0, 4));
    int64_t before = calls();
    ASSERT(run_module_file(proc, module_files_main(files)) != 0 && calls() == before + 1);
    const exception_trace_t *trace = proc->main_thread->exception.trace;
    ASSERT(trace && exception_trace_frame(trace, 0)->native_entry);
    string_value_t text = format_exception_trace(proc, trace);
    ASSERT(STRSTR(text.data, U"math@0: math.goat (external file #0):2:11, f [native entry]"));
    ASSERT(!STRSTR(text.data, U"private") && !STRSTR(text.data, U"throw 123"));
    ASSERT(run_module_file(proc, module_files_main(files)) != 0 && calls() == before + 1);
    ASSERT(proc->main_thread->exception.trace == trace);
    string_value_t repeated = format_exception_trace(proc, proc->main_thread->exception.trace);
    ASSERT(STRCMP(text.data, repeated.data) == 0);
    FREE_STRING(text);
    FREE_STRING(repeated);
    destroy_process(proc);
    free_module_compilation(compilation);
    clear_module_compilation_error(&error);
    return true;
}

static bool invalid_boolean_result(void) {
    bytecode_t *code = compile(U"var f=func(flag){throw 123;};var caught=false;"
                               U"try {f(true);} catch(e){caught=true;}");
    ASSERT(code && bind_function(code, 0, 7));
    process_t *proc = create_process();
    ASSERT(run(proc, code) != 0);
    ASSERT(proc->main_thread->native_status == GOAT_NATIVE_BAD_REQUEST);
    ASSERT(proc->main_thread->native_attempts == 1 && !proc->main_thread->native_successes);
    ASSERT(!proc->main_thread->exception.value);
    ASSERT(proc->main_thread->data_stack->size == 1);
    ASSERT(peek_object_from_stack(proc->main_thread->data_stack, 0) == get_boolean_object(true));
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static bool fallback_exception(void) {
    bytecode_t *code = compile(U"var f=func(n){throw n;};var caught=false;"
                               U"try {f(true);} catch(e){caught=e;}");
    ASSERT(code && bind_function(code, 0, 1));
    process_t *proc = create_process();
    int64_t before = calls();
    ASSERT(!run(proc, code) && calls() == before);
    ASSERT(variable(proc, U"caught") == get_boolean_object(true));
    ASSERT(!proc->main_thread->exception.value && !proc->main_thread->native_status);
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

static long unload_count(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    FSEEK(file, 0, SEEK_END);
    long size = FTELL(file);
    FCLOSE(file);
    return size;
}

/** Native descriptors keep actual library code mapped even after the parent
 * wrapper and VM have gone. Slot arrays are independent, not shared bindings. */
static bool standalone_image_lease(const char *path, const char *marker) {
    for (size_t reverse = 0; reverse < 2; ++reverse) {
        long before = unload_count(marker);
        native_library_result_t loaded = load_native_library(path);
        ASSERT(loaded.status == NATIVE_LIBRARY_OK);
        library = loaded.library;
        bytecode_t *parent = compile(U"var f=func(n){return n;};");
        ASSERT(parent && bind_function(parent, 0, 1));
        instr_index_t instruction = function_instruction(parent, 0);
        native_function_descriptor_t *descriptor =
            get_bytecode_native_function(parent, instruction);
        bytecode_t *leases[] = {retain_standalone_bytecode(parent),
                                retain_standalone_bytecode(parent)};
        ASSERT(leases[0] && leases[1]);
        ASSERT(leases[0]->buffer == parent->buffer && leases[1]->buffer == parent->buffer);
        ASSERT(leases[0]->native_functions != parent->native_functions
               && leases[1]->native_functions != leases[0]->native_functions);
        ASSERT(get_bytecode_native_function(leases[0], instruction) == descriptor
               && get_bytecode_native_function(leases[1], instruction) == descriptor);
        process_t *owner = create_process();
        ASSERT(!run(owner, parent));
        destroy_native_library_result(&loaded);
        library = NULL;
        collect_garbage(owner);
        destroy_process(owner);
        free_bytecode(parent);
        ASSERT(unload_count(marker) == before);
        ASSERT(!leases[0]->declaration_unit && !leases[1]->declaration_unit);
        ASSERT(validate_bytecode_image(leases[0]) && validate_bytecode_image(leases[1]));
        free_bytecode(leases[reverse]);
        ASSERT(unload_count(marker) == before);
        ASSERT(get_bytecode_native_function(leases[1 - reverse], instruction) == descriptor);
        ASSERT(get_native_function_entry_count(descriptor) > 0);
        free_bytecode(leases[1 - reverse]);
        ASSERT(unload_count(marker) == before + 1);
    }
    return true;
}

static bool lifetime(const char *path, const char *marker) {
    for (int route = 0; route < 3; route++) {
        long before = unload_count(marker);
        native_library_result_t loaded = load_native_library(path);
        ASSERT(loaded.status == NATIVE_LIBRARY_OK);
        library = loaded.library;
        bytecode_t *code = compile(route == 1 ? U"var maker=func(){const local=func(n){return "
                                                U"n;};return local;};var f=maker();var alias=f;"
                                              : U"var f=func(n){return n;};var alias=f;");
        ASSERT(code && bind_function(code, route == 1 ? 1 : 0, 1));
        destroy_native_library_result(&loaded);
        library = NULL;
        process_t *proc = create_process();
        ASSERT(!run(proc, code));
        free_bytecode(code);
        collect_garbage(proc);
        ASSERT(unload_count(marker) == before);
        object_t *function = variable(proc, U"alias");
        push_object_onto_stack(proc->main_thread->data_stack, create_integer_object(proc, 888));
        ASSERT(call_object(function, 1, NULL, proc->main_thread));
        ASSERT(
            get_object_integer_value(peek_object_from_stack(proc->main_thread->data_stack, 0)).value
            == 888);
        if (route < 2) {
            object_t *key = create_string_object(proc, STATIC_STRING(U"f"));
            ASSERT(set_object_property(proc->main_thread->context->data, key, get_null_object())
                   == MSTAT_OK);
            DECREF(key);
            ASSERT(unload_count(marker) == before);
            /* Route 0: final DECREF; route 1: an unreachable reference cycle. */
            key = create_string_object(proc, STATIC_STRING(U"alias"));
            ASSERT(set_object_property(proc->main_thread->context->data, key, get_null_object())
                   == MSTAT_OK);
            DECREF(key);
            if (route == 1) {
                ASSERT(unload_count(marker) == before);
                collect_garbage(proc);
            }
            ASSERT(unload_count(marker) == before + 1);
        }
        destroy_process(proc);
        ASSERT(unload_count(marker) == before + 1);
    }
    return true;
}

typedef struct {
    char bytes[128];
    size_t length;
    unsigned failure, writes, flushes;
} output_probe_t;

static int probe_write(void *payload, const uint8_t *data, size_t size, size_t *used) {
    output_probe_t *probe = payload;
    ++probe->writes;
    if (size > sizeof(probe->bytes) - probe->length)
        return 99;
    *used = size > 2 ? 2 : size;
    memcpy(probe->bytes + probe->length, data, *used);
    probe->length += *used;
    return probe->failure == 1 ? 17 : 0;
}

static int probe_flush(void *payload) {
    output_probe_t *probe = payload;
    ++probe->flushes;
    return probe->failure == 2 ? 17 : 0;
}

static int probe_close(void *payload) {
    (void)payload;
    return 0;
}

static void probe_dispose(void *payload) {
    (void)payload;
}

/** The descriptor and its mapped library remain valid for a real deferred
 * standalone CALL after the creator VM and code wrapper have been destroyed. */
static bool cold_child_native_output(void) {
    static const byte_stream_backend_t backend = {.write_text = probe_write,
                                                  .flush = probe_flush,
                                                  .error = file_stream_error};
    bytecode_t *code = compile(U"const f=func(n){println(n);return n;};");
    ASSERT(code && bind_function(code, 0, 9));
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    object_t *entry = variable(parent, U"f");
    cold_child_t *children[2];
    process_execution_enter(parent);
    for (size_t i = 0; i < 2; ++i)
        ASSERT(!prepare_cold_child(parent,
                                   entry,
                                   code,
                                   NULL,
                                   "/test/cold.goat",
                                   NULL,
                                   NULL,
                                   children + i));
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(code);
#ifdef _WIN32
    const char *line = "42\r\n";
#else
    const char *line = "42\n";
#endif
    for (size_t i = 0; i < 2; ++i) {
        process_t *child = cold_child_process(children[i]);
        output_probe_t probe = {0};
        resource_control_t *control = create_resource_control(&probe, probe_close, probe_dispose);
        ASSERT(control && !child->standard_streams[STANDARD_OUTPUT]);
        child->standard_streams[STANDARD_OUTPUT] =
            create_native_byte_stream(child, control, &backend, STREAM_WRITABLE, NULL);
        ASSERT(!probe.length);
        module_loading_options_t options = {.mode = i ? NATIVE_REQUIRED : NATIVE_OFF};
        object_t *arg = create_integer_object(child, 42);
        ASSERT(!run_cold_child(children[i], &options, &arg, 1));
        DECREF(arg);
        ASSERT(child->main_thread->native_attempts == i);
        ASSERT(get_object_integer_value(peek_object_from_stack(child->main_thread->data_stack, 0))
                   .value
               == 42);
        ASSERT(probe.length == strlen(line) && !memcmp(probe.bytes, line, probe.length));
        destroy_cold_child(children[i]);
    }
    return true;
}

static bool retained_cross_image_native(void) {
    static const byte_stream_backend_t backend = {.write_text = probe_write,
                                                  .flush = probe_flush,
                                                  .error = file_stream_error};
    bytecode_t *a = compile(U"const f=func(n){println(n);return n;};");
    bytecode_t *b = compile(U"const invoke=func(f){return f(42);};");
    ASSERT(a && b && bind_function(a, 0, 9));
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child && !run(parent, a));
    const bytecode_function_t *body =
        resolve_parent_independent_function(variable(parent, U"f"), a);
    ASSERT(body && body->parameter_count == 1);
    standalone_image_t *image = prepare_standalone_image(a);
    ASSERT(image && attach_standalone_image(child, image));
    object_t *builtin = &child->builtins;
    object_t *closure = create_user_defined_object_in_file(child,
                                                           (object_array_t){&builtin, 1},
                                                           standalone_image_module(image),
                                                           0);
    object_t **names = ALLOC(sizeof(*names));
    names[0] = create_string_object(child, STATIC_STRING(U"n"));
    bytecode_t *code = standalone_image_code(image);
    object_t *function =
        create_function_object(child,
                               names,
                               1,
                               body->body,
                               closure,
                               get_bytecode_native_function(code, body->instruction),
                               false);
    ASSERT(function);
    DECREF(names[0]);
    DECREF(closure);
    set_function_code_identity(function, bytecode_image_identity(code), body->id, true);
    gc_root_handle_t root = register_gc_root(child, function);
    ASSERT(root.serial);
    DECREF(function);
    destroy_process(parent);
    free_bytecode(a);
    output_probe_t probe = {0};
    resource_control_t *control = create_resource_control(&probe, probe_close, probe_dispose);
    ASSERT(control);
    child->standard_streams[STANDARD_OUTPUT] =
        create_native_byte_stream(child, control, &backend, STREAM_WRITABLE, NULL);
    process_execution_enter(child);
    ASSERT(configure_native_vm_exit(child));
    process_execution_leave(child);
    ASSERT(!run(child, b));
    ASSERT(!run_vm_function_entry(child, b, variable(child, U"invoke"), &function, 1, false));
    ASSERT(
        child->main_thread->native_attempts == 1
        && get_object_integer_value(peek_object_from_stack(child->main_thread->data_stack, 0)).value
               == 42);
#ifdef _WIN32
    const char *line = "42\r\n";
#else
    const char *line = "42\n";
#endif
    ASSERT(probe.length == strlen(line) && !memcmp(probe.bytes, line, probe.length));
    ASSERT(unregister_gc_root(child, root));
    destroy_process(child);
    free_bytecode(b);
    return true;
}

/** Compare unoptimized bytecode and a real shared-library call using the same stdout backend. */
static bool integer_output(void) {
    static const byte_stream_backend_t backend = {.write_text = probe_write,
                                                  .flush = probe_flush,
                                                  .error = file_stream_error};
#ifdef _WIN32
    const char *expected = "0\r\n-37\r\n-9223372036854775808\r\n9223372036854775807\r\n";
    const char *line = "12345\r\n";
#else
    const char *expected = "0\n-37\n-9223372036854775808\n9223372036854775807\n";
    const char *line = "12345\n";
#endif
    for (unsigned failure = 0; failure <= 2; ++failure) {
        for (unsigned native = 0; native <= 1; ++native) {
            bytecode_t *code = compile(
                failure ? U"const f=func(n){println(n); return n;};var caught=0;"
                          U"try {f(12345);}catch(e){if(e==\"File I/O error (17)\")caught=1;}"
                        : U"const f=func(n){println(n); return n;};"
                          U"f(0);f(-37);f(-9223372036854775808);f(9223372036854775807);");
            ASSERT(code && (!native || bind_function(code, 0, 9)));
            process_t *proc = create_process();
            output_probe_t probe = {.failure = failure};
            resource_control_t *control =
                create_resource_control(&probe, probe_close, probe_dispose);
            ASSERT(control && !proc->standard_streams[STANDARD_OUTPUT]);
            proc->standard_streams[STANDARD_OUTPUT] =
                create_native_byte_stream(proc, control, &backend, STREAM_WRITABLE, NULL);
            ASSERT(!run(proc, code));
            ASSERT(proc->main_thread->native_attempts == native * (failure ? 1 : 4));
            ASSERT(!proc->main_thread->native_retries);
            if (failure)
                ASSERT(integer_variable(proc, U"caught", 1));
            const char *bytes = failure == 1 ? "12" : failure == 2 ? line : expected;
            ASSERT(probe.length == strlen(bytes) && !memcmp(probe.bytes, bytes, probe.length));
            ASSERT(probe.flushes == (failure == 1 ? 0u : failure == 2 ? 1u : 4u));
            ASSERT(failure != 1 || probe.writes == 1);
            free_bytecode(code);
            destroy_process(proc);
        }
    }
    return true;
}

/** A closed stdout is a Goat exception, even though no bytes were accepted. */
static bool closed_output(void) {
    for (unsigned native = 0; native <= 1; ++native) {
        bytecode_t *code =
            compile(U"const f=func(n){println(n); return n;};var caught=0;stdout.close();"
                    U"try {f(0);}catch(e){if(e==Exceptions.INVALID_OPERATION)caught=1;}");
        ASSERT(code && (!native || bind_function(code, 0, 9)));
        process_t *proc = create_process();
        ASSERT(!run(proc, code) && integer_variable(proc, U"caught", 1));
        ASSERT(proc->main_thread->native_attempts == native && !proc->main_thread->native_retries);
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

typedef struct {
    process_t *process;
    process_control_t *control;
    unsigned writes, flushes;
    bool fail;
} late_native_output_t;

static int late_native_write(void *opaque, const uint8_t *data, size_t size, size_t *used) {
    late_native_output_t *output = opaque;
    if (!data || !size || output->writes++)
        abort();
    if (output->control) {
        if (request_controlled_process_stop(output->control, 9) != PROCESS_CONTROL_ACCEPTED)
            abort();
    } else if (!request_process_stop(output->process, 9)) {
        abort();
    }
    /* This real shared-library service was already admitted. Its late success
       or failure is allowed, but it cannot change the selected VM outcome. */
    *used = output->fail ? 0 : size;
    return output->fail ? 17 : 0;
}

static int late_native_flush(void *opaque) {
    late_native_output_t *output = opaque;
    output->flushes++;
    return 0;
}

static bool discard_legacy_late_return(void) {
    static const byte_stream_backend_t backend = {.write_text = late_native_write,
                                                  .flush = late_native_flush};
    for (unsigned controlled = 0; controlled <= 1; ++controlled)
        for (unsigned fail = 0; fail <= 1; fail++) {
            bytecode_t *code =
                compile(U"const f=func(n){println(n);return n;}; var result=f(1); var late=99;");
            ASSERT(code && bind_function(code, 0, 9));
            process_t *proc = create_process();
            process_registration_t registration = {0};
            process_registry_t *registry = NULL;
            process_completion_t *completion = NULL;
            process_control_t *terminal = NULL;
            if (controlled) {
                registry = create_process_registry(&registration);
                completion = create_process_completion();
                ASSERT(registry && completion);
                uint64_t ticket = reserve_process_start(completion);
                terminal = prepare_process_control(completion, NULL);
                ASSERT(ticket && terminal);
                process_execution_enter(proc);
                ASSERT(configure_process_host_registration(proc, &registration));
                admit_process_control(terminal, proc);
                process_execution_leave(proc);
                ASSERT(resolve_process_start(completion, ticket, true));
            }
            late_native_output_t output = {.process = proc, .control = terminal, .fail = fail != 0};
            resource_control_t *control =
                create_resource_control(&output, probe_close, probe_dispose);
            ASSERT(control);
            proc->standard_streams[STANDARD_OUTPUT] =
                create_native_byte_stream(proc, control, &backend, STREAM_WRITABLE, NULL);
            ASSERT(run(proc, code) == 9 && process_stop_code(proc) == 9);
            ASSERT(proc->main_thread->native_attempts == 1 && !proc->main_thread->native_retries);
            ASSERT(!proc->main_thread->native_successes && !proc->main_thread->native_status
                   && !proc->main_thread->exception.value && !proc->native_failed);
            ASSERT(output.writes == 1 && output.flushes == !fail && !variable(proc, U"late"));
            process_finisher_t finisher = {0};
            if (controlled) {
                process_outcome_t winner = {0};
                finish_process_control(terminal,
                                       (process_outcome_t){PROCESS_RETURNED, 0},
                                       &winner,
                                       &finisher);
                ASSERT(winner.kind == PROCESS_STOPPED && winner.code == 9
                       && !read_process_completion(completion, NULL));
            }
            free_bytecode(code);
            destroy_process(proc);
            if (controlled) {
                ASSERT(publish_process_completion(&finisher)
                       && retire_process_registration(&registration, 9)
                       && wait_process_registry(registry) == 9);
                destroy_process_registry(registry);
                release_process_control(terminal);
                release_process_completion(completion);
            }
        }
    return true;
}

/** Even a nominally pure adapter must not replay a partially completed operation. */
static bool effect_veto(void) {
    for (unsigned mode = 41; mode <= 43; ++mode) {
        gchar_t source[160];
        SNPRINTF(source, 160, U"const f=func(n){return n;};var a=f(%u);var b=f(4);", mode);
        bytecode_t *code = compile(source);
        ASSERT(code && bind_function(code, 0, 6));
        process_t *proc = create_process();
        int64_t before = calls();
        int status = run(proc, code);
        thread_t *thread = proc->main_thread;
        ASSERT(calls() == before + 1);
        if (mode == 43) {
            ASSERT(!status && thread->native_successes == 1 && thread->native_retries == 1);
            ASSERT(integer_variable(proc, U"a", 43) && integer_variable(proc, U"b", 4));
        } else {
            ASSERT(status && thread->native_attempts == 1 && !thread->native_retries);
            ASSERT(!thread->native_successes && !thread->exception.value);
            ASSERT(thread->native_status
                   == (mode == 41 ? GOAT_NATIVE_RESOURCE_LIMIT : GOAT_NATIVE_EXTERNAL_ERROR));
            ASSERT(exception_trace_frame(thread->exception.trace, 0)->native_entry);
        }
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

/** The effect veto must preserve a catchable service failure on return to the VM. */
static bool exception_after_effect(void) {
    for (unsigned native = 0; native < 2; ++native) {
        bytecode_t *code =
            compile(U"const f=func(n){exit(n);};var caught=0;"
                    U"try {f(256);}catch(e){if(e==Exceptions.INVALID_ARGUMENT)caught=1;}");
        ASSERT(code && (!native || bind_function(code, 0, 6)));
        process_t *proc = create_process();
        int64_t before = calls();
        ASSERT(!run(proc, code) && integer_variable(proc, U"caught", 1));
        ASSERT(calls() == before + native);
        ASSERT(proc->main_thread->native_attempts == native && !proc->main_thread->native_retries);
        free_bytecode(code);
        destroy_process(proc);
    }
    return true;
}

/** @brief A bytecode exception must unwind the retry scope, including nested TRY contexts. */
static bool retry_exception(void) {
    bytecode_t *code = compile(U"const g=func(n){return n;};"
                               U"const f=func(n){try {g(n);throw n;}catch(e){g(e);throw e;}};"
                               U"var caught=0;try {f(4);}catch(e){caught=e;}var after=g(7);");
    ASSERT(code && bind_function(code, 0, 1) && bind_function(code, 1, 6));
    process_t *proc = create_process();
    ASSERT(!run(proc, code));
    thread_t *thread = proc->main_thread;
    ASSERT(integer_variable(proc, U"caught", 4) && integer_variable(proc, U"after", 7));
    ASSERT(thread->native_attempts == 2 && thread->native_retries == 1
           && thread->native_successes == 1 && !thread->context->native_disabled
           && !thread->native_status && !thread->exception.value && !thread->data_stack->size);
    free_bytecode(code);
    destroy_process(proc);
    return true;
}

/** @brief Generated adapters validate extras, not just their typed formal prefix. */
typedef struct {
    uint32_t ids[32];
    size_t count;
} reported_chain_t;

static void GOAT_NATIVE_CALL collect_frame(void *state, uint32_t id) {
    reported_chain_t *chain = state;
    if (chain->count < 32)
        chain->ids[chain->count] = id;
    ++chain->count;
}

/** The first three declarations precede the shared down, middle and outer fixture. */
static bool generated_failure_chain(void) {
    const goat_native_entry_v2_t *outer = NULL;
    for (uint32_t i = 0; i < get_native_library_entry_count(library); ++i) {
        const goat_native_entry_v2_t *entry = get_native_library_entry(library, i);
        if (entry->function_id == 6)
            outer = entry;
    }
    ASSERT(outer);
    reported_chain_t chain = {0};
    goat_native_services_v2_t services = *test_context().services;
    services.struct_size = sizeof(services);
    services.report_frame = collect_frame;
    goat_native_context_v2_t context = {&services, &chain};
    goat_native_value_v2_t arg = {.type = GOAT_NATIVE_I64, .value.integer = 48};
    goat_native_value_v2_t result = {.type = GOAT_NATIVE_I64, .value.integer = 777};
    ASSERT(outer->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    ASSERT(result.type == GOAT_NATIVE_I64 && result.value.integer == 777);
    ASSERT(chain.count >= 2 && chain.count <= 32);
    ASSERT(chain.ids[chain.count - 1] == 5);
    for (size_t i = 0; i + 1 < chain.count; i++)
        ASSERT(chain.ids[i] == 4);
    chain.count = 0;
    arg.value.integer = 1;
    ASSERT(outer->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result) == GOAT_NATIVE_OK);
    ASSERT(!chain.count && result.type == GOAT_NATIVE_I64 && !result.value.integer);
    return true;
}

static bool generated_actual_validation(void) {
    const goat_native_entry_v2_t *entry = NULL;
    for (uint32_t i = 0; i < get_native_library_entry_count(library); i++) {
        const goat_native_entry_v2_t *candidate = get_native_library_entry(library, i);
        if (candidate->function_id == 1 && candidate->parameter_count == 1
            && candidate->parameter_types[0] == GOAT_NATIVE_I64)
            entry = candidate;
    }
    ASSERT(entry);
    goat_native_value_v2_t args[2] = {{.type = GOAT_NATIVE_I64, .value.integer = 17},
                                      {.type = GOAT_NATIVE_NULL}};
    goat_native_value_v2_t result = {0};
    ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 2, args, &result) == GOAT_NATIVE_OK);
    ASSERT(result.type == GOAT_NATIVE_I64 && result.value.integer == 17);
    goat_native_string_view_v2_t invalid_string = {.data = NULL, .length = 1};
    const goat_native_value_v2_t invalid[] = {
        {.type = GOAT_NATIVE_NULL, .reserved = 1},
        {.type = GOAT_NATIVE_NULL, .value.integer = 1},
        {.type = UINT32_MAX},
        {.type = GOAT_NATIVE_BOOL, .value.boolean = 2},
        {.type = GOAT_NATIVE_STRING, .value.string = NULL},
        {.type = GOAT_NATIVE_STRING, .value.string = &invalid_string},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        args[1] = invalid[i];
        ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
               == GOAT_NATIVE_BAD_REQUEST);
    }
    args[1] = (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    ASSERT(test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 2, args, &result) == GOAT_NATIVE_OK);
    ASSERT(result.type == GOAT_NATIVE_I64 && result.value.integer == 17);
    return true;
}

bool test_native_calls(const char *provider, const char *generated, const char *marker) {
    remove(marker);
    test_output_start("native call");
    native_library_result_t loaded = load_native_library(provider);
    if (loaded.status != NATIVE_LIBRARY_OK) {
        FPRINTF(stderr, "%s\n", loaded.diagnostic);
        destroy_native_library_result(&loaded);
        test_output_case(false, "load provider");
        test_output_summary("Native call", 0, 1);
        return false;
    }
    library = loaded.library;
    int passed = 0, failed = 0;

    const struct {
        const char *name;
        bool (*test)(void);
    } tests[] = {
        {"FUNC metadata validation and unchanged serialized bytes", metadata},
        {"legacy image native binding never grants missing parent proof", unproved_native_image},
        {"exact numeric signatures and mixed argument order", exact_types},
        {"all six nullable contracts and direct malformed slots", nullable_direct},
        {"nullable legacy VM tags and ambiguous pre-entry fallback", nullable_vm},
        {"nullable malformed result is terminal after effect", nullable_failure_terminal},
        {"missing, nonnumeric and unavailable signatures fall back", fallback},
        {"evaluation order, extras, aliases, rebinding and builtins", evaluation_and_identity},
        {"actual payload preserves extras and null; unsupported extras fall back",
         actual_argument_transport},
        {"native call preserves context, stack and numeric edges", native_without_context},
        {"backend failures stop without retry or Goat catch", backend_failures},
        {"native failure preserves foreign callee origin and caller", foreign_native_origin},
        {"adapter reports bounded nested failure frames", reported_frames},
        {"nested native origins preserve recursion and VM caller", nested_native_origin},
        {"native diagnostics resolve compiled logical source mapping", mapped_native_origin},
        {"noncanonical boolean results are rejected before commit", invalid_boolean_result},
        {"unmatched signature preserves bytecode throw/catch", fallback_exception},
        {"integer output matches VM on short writes and errors", integer_output},
        {"retained cross-image native output", retained_cross_image_native},
        {"standalone cold child executes retained native and VM output identically",
         cold_child_native_output},
        {"closed stdout raises the same exception as bytecode", closed_output},
        {"legacy adapter ignores late success or service failure after VM stop",
         discard_legacy_late_return},
        {"nested service effects veto replay only for their own invocation", effect_veto},
        {"service exception after effect reaches VM catch", exception_after_effect},
        {"resource retry scope restores native entry after exception unwind", retry_exception}};

    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        size_t memory = get_allocated_memory_size();
        bool ok = tests[i].test();
        ok = ok && memory == get_allocated_memory_size();
        test_output_case(ok, "%s", tests[i].name);
        passed += ok;
        failed += !ok;
    }
    destroy_native_library_result(&loaded);
    library = NULL;
    size_t memory = get_allocated_memory_size();
    bool ok = lifetime(provider, marker);
    ok = ok && memory == get_allocated_memory_size();
    test_output_case(ok,
                     "library survives metadata, then unloads on DECREF, GC and process release");
    passed += ok;
    failed += !ok;
    memory = get_allocated_memory_size();
    ok = standalone_image_lease(provider, marker);
    ok = ok && memory == get_allocated_memory_size();
    test_output_case(ok, "immutable standalone code and native lease outlive parent VM");
    passed += ok;
    failed += !ok;
    loaded = load_native_library(generated);
    library = loaded.library;
    /* The generated provider has the same first three function identities. */
    if (loaded.status == NATIVE_LIBRARY_OK) {
        bytecode_t *code =
            compile(U"var f=func(n){return n;};var g=func(a,b){return a-b;};"
                    U"var z=func(){return 42;};var a=f(77);var b=f(2.5);var c=g(8,0.5);var d=z();");
        ok = code && bind_function(code, 0, 1) && bind_function(code, 1, 2)
             && bind_function(code, 2, 3);
        process_t *proc = create_process();
        /* Trap bytecode entry: a silently falling-back implementation must fail this test. */
        for (size_t i = 0; code && i < code->instructions_count; i++)
            if (((instruction_t *)code->instructions)[i].opcode == FUNC)
                ((instruction_t *)
                     code->instructions)[((instruction_t *)code->instructions)[i - 1].arg1] =
                    (instruction_t){.opcode = END};
        ok = ok && !run(proc, code) && integer_variable(proc, U"a", 77) && variable(proc, U"b")
             && is_real_object(variable(proc, U"b"))
             && get_object_real_value(variable(proc, U"b")).value == 2.5 && variable(proc, U"c")
             && get_object_real_value(variable(proc, U"c")).value == 7.5
             && integer_variable(proc, U"d", 42);
        if (code)
            free_bytecode(code);
        destroy_process(proc);
    } else {
        ok = false;
    }
    bool frames = loaded.status == NATIVE_LIBRARY_OK && generated_failure_chain();
    test_output_case(frames, "generated failure reports nested callees only on unwind");
    passed += frames;
    failed += !frames;
    bool validation = loaded.status == NATIVE_LIBRARY_OK && generated_actual_validation();
    test_output_case(validation, "generated adapters reject malformed extra actual values");
    passed += validation;
    failed += !validation;
    destroy_native_library_result(&loaded);
    library = NULL;
    test_output_case(ok, "generated adapters execute through CALL with bytecode bodies disabled");
    passed += ok;
    failed += !ok;
    test_output_summary("Native call", passed, failed);
    return failed == 0;
}
