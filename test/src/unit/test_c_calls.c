/** @file test_c_calls.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Static specialization selection and left-to-right call arguments.
 */
#include "test_c_calls.h"

#include "analysis/abstract_state.h"
#include "analysis/analysis.h"
#include "analysis/c_storage.h"
#include "analysis/native_cycle_budget.h"
#include "analysis/native_ownership.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "codegen/c_control.h"
#include "codegen/c_module.h"
#include "codegen/c_module_output.h"
#include "goat/unicode.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "test_macro.h"

#include <stdio.h>

static node_t *analyzed(arena_t *arena, const gchar_t *source) {
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    bool success = root && !analyze(root, &memory, options, NULL);
    destroy_options(options);
    return success ? root : NULL;
}

static c_generated_expression_t (*probe_original)(const node_t *, c_generation_context_t *);

/** @brief Counts actual generated calls without changing the analyzer's fixture. */
static c_generated_expression_t counted_return(const node_t *node,
                                               c_generation_context_t *context) {
    c_generated_expression_t result = probe_original(node, context);
    if (!result.success)
        return result;
    source_builder_t *prelude = create_source_builder();
    add_static_source(prelude, 0, U"goat_call_trace++;");
    c_emit_prelude(result.prelude, prelude, 0);
    if (result.prelude)
        destroy_source_builder(result.prelude);
    result.prelude = prelude;
    return result;
}

bool append_c_call_tests(source_builder_t *output, source_builder_t *checks) {
    add_static_source(output, 0, U"static volatile int goat_call_trace;");

    const struct {
        const gchar_t *source, *check;
        size_t function_id;
        bool real;
    } fixtures[] = {
        {U"const leaf=func(n){return n+1;};const f=func(n){return leaf(n)*2;};f(1);",
         U"(4)==10 && goat_call_case0(INT64_MAX)==INT64_MAX",
         2},
        {U"const f=func(n){return leaf(n);};const leaf=func(n){return n+2;};f(1);", U"(5)==7", 1},
        {U"const leaf=func(a,b){return a*10+b;};const f=func(n){var x=n;return "
         U"leaf((x=x+1),(x=x+2));};f(1);",
         U"(3)==46",
         2},
        {U"const leaf=func(a,b){return a*10+b;};const f=func(n){var x=n;return "
         U"leaf(x,(x=x+1));};f(1);",
         U"(3)==34",
         2},
        {U"const leaf=func(a){return a;};const f=func(n){var x=n;var v=leaf(x,(x=x+2));return "
         U"v*10+x;};f(1);",
         U"(3)==35",
         2},
        {U"const leaf=func(){return 7;};const f=func(n){var x=n;var v=leaf((x=x+1),(x=x+2));return "
         U"v*10+x;};f(1);",
         U"(3)==76",
         2},
        {U"const leaf=func(n){return n*2;};const pair=func(a,b){return a*10+b;};const "
         U"f=func(n){var x=n;return pair(leaf(x=x+1),leaf(x=x+2));};f(1);",
         U"(3)==92",
         3},
        {U"const leaf=func(n){return n+0.5;};const f=func(n){return leaf(n)*2.0;};f(1);",
         U"(2)==5.0",
         2},
        {U"const leaf=func(n){return n+n;};const f=func(n){return leaf(n);};f(1);f(1.5);",
         U"(INT64_MAX)==INT64_MAX",
         2},
        {U"const leaf=func(n){return n+n;};const f=func(n){return leaf(n);};f(1);f(1.5);",
         U"(1.5)==3.0 && signbit(goat_call_case9(-0.0)) && isnan(goat_call_case9(NAN)) && "
         U"goat_call_case9(INFINITY)==INFINITY",
         2,
         true},
        {U"const leaf=func(a,b){return a-b;};const f=func(n){return leaf(n,0.5);};f(1);",
         U"(2)==1.5",
         2},
        {U"const leaf=func(a,b){return a-b;};const f=func(n){return leaf(0.5,n);};f(1);",
         U"(2)==-1.5",
         2},
        {U"const leaf=func(n){return n+3;};const alias=leaf;const another=alias;const "
         U"f=func(n){return another(n);};f(1);",
         U"(2)==5",
         2},
        {U"const print=func(n){return n+1;};const f=func(n){return print(n);};f(1);", U"(3)==4", 2},
        {U"const leaf=func(n){return n*2;};const f=func(n){var "
         U"x=n;if(n<0){x=leaf(x=x-1);}else{x=leaf(x=x+1);}return x;};f(1);",
         U"(-3)==-8 && goat_call_case14(3)==8",
         2},
        {U"const leaf=func(n){return n;};const f=func(n){var x=n;leaf(x=x+2);return x;};f(1);",
         U"(3)==5",
         2},
        {U"const abs=func(n){return n-1;};const f=func(n){return abs(n);};f(1);", U"(-2)==-3", 2},
        {U"const leaf=func(n){return n;};const f=func(n){return leaf(n,n>0);};f(1);",
         U"(-7)==-7",
         2},
        {U"const leaf=func(){return 42;};const f=func(){return leaf();};f();", U"()==42", 2},
        {U"const leaf=func(n){return n;};const f=func(n){var x=n;return "
         U"leaf(x=x+1)+leaf(x=x+2);};f(1);",
         U"(3)==10",
         2},
        {U"const leaf=func(n){return n+2;};const middle=func(n){return leaf(n)*3;};const "
         U"f=func(n){var x=middle(n);return leaf(x);};f(1);",
         U"(2)==14",
         3},
        {U"const leaf=func(n){return n+1.0;};const f=func(n){return leaf(n)-n;};f(1.0);",
         U"(0x1p53)==0.0",
         2,
         true},
        {U"const leaf=func(n){return n+1;};const f=func(n){var x=n;if(n<0){return "
         U"leaf(x=x-1);}return leaf(x=x+1)+leaf(x=x+2);};f(1);",
         U"(3)==12 && goat_call_trace==2",
         2},
        {U"const f=func(n){return atan(n);};f(1);", U"(1)==atan(1.0)", 1},
        {U"const f=func(n){return atan(n,1);};f(1);", U"(2)==atan2(2.0,1.0)", 1},
        {U"const f=func(n){var x=n;return atan(x=x+1,x=x+2);};f(1);", U"(1)==atan2(2.0,4.0)", 1},
        {U"const f=func(n){return cos(n);};f(1);", U"(1)==cos(1.0)", 1},
        {U"const f=func(n){return sin(n);};f(1.5);", U"(1.5)==sin(1.5)", 1, true},
        {U"const f=func(n){return sqrt(n);};f(1);", U"(1)==sqrt(1.0)", 1},
        {U"const f=func(n){return pow(n,2);};f(1);", U"(2)==pow(2.0,2.0)", 1},
        {U"const f=func(a,b){return fmod(a,b);};f(7,3);", U"(7,3)==fmod(7.0,3.0)", 1},
        {U"const f=func(n){var x=n;return pow(x=x+1,x=x+2);};f(1);", U"(1)==16.0", 1},
        {U"const f=func(n){return max(n,1);};f(1);", U"(1)==fmax(1.0,1.0)", 1},
        {U"const f=func(n){return min(n,1);};f(1);", U"(1)==fmin(1.0,1.0)", 1},
        {U"const f=func(n){return sign(n);};f(-3);", U"(-3)==-1", 1},
        {U"const f=func(n){return int(n);};f(1.5);", U"(1.5)==1", 1, true}};

    for (size_t i = 0; i < sizeof(fixtures) / sizeof(*fixtures); i++) {
        arena_t *arena = create_arena(32);
        node_t *root = analyzed(arena, fixtures[i].source);
        c_module_t *module = root ? create_c_module(arena, root) : NULL;
        bool success = module && module->count && module->count == module->available_count;
        c_module_function_t *selected = NULL;
        for (c_module_function_t *entry = success ? module->head : NULL; entry;
             entry = entry->next) {
            bool real = entry->summary->parameter_count
                        && entry->summary->parameter_types[0]->type == LATTICE_REAL;
            bool choose = entry->function_id == fixtures[i].function_id && real == fixtures[i].real;
            string_value_t name = choose ? format_string(U"goat_call_case%zu", i)
                                         : format_string(U"goat_calls%zu_%s", i, entry->name.data);
            entry->name = copy_string_to_arena(arena, name.data, name.length);
            FREE_STRING(name);
            if (choose)
                selected = entry;
        }
        success &= selected != NULL;
        for (c_module_function_t *entry = success ? module->head : NULL; entry && success;
             entry = entry->next) {
            for (c_generation_callee_t *callee = entry->callees; callee;
                 callee = (c_generation_callee_t *)callee->next)
                callee->name = c_module_find(module, callee->summary)->name;
            node_t *probe =
                i == 22 && entry->function_id == 1
                    ? (node_t *)replacement_original(get_node_child(
                          get_node_child(get_node_child(entry->summary->function, 1), 0),
                          0))
                    : NULL;
            node_vtbl_t *original = probe ? probe->vtbl : NULL;
            node_vtbl_t overridden;
            if (probe) {
                overridden = *original;
                probe_original = original->generate_c_code;
                overridden.generate_c_code = counted_return;
                probe->vtbl = &overridden;
            }
            c_generation_result_t result =
                generate_c_function(entry->summary, entry->name, NULL, entry->callees);
            if (probe)
                probe->vtbl = original;
            success = result.status == C_GENERATION_OK;
            if (success)
                add_formatted_source(output, 0, result.source);
            else {
                FPRINTF(stderr,
                        "Call emission status %d at %ls\n",
                        result.status,
                        result.failed_node ? result.failed_node->vtbl->type_name : U"none");
                FREE_STRING(result.source);
            }
        }
        if (i == 22)
            add_static_source(checks, 1, U"goat_call_trace=0;");
        if (success)
            add_source(
                checks,
                1,
                U"if (!(%s%s)) { fprintf(stderr, \"call fixture %zu failed\\n\"); return 107; }",
                selected->name.data,
                fixtures[i].check,
                i);
        else
            FPRINTF(stderr, "Call fixture %zu failed: %ls\n", i, fixtures[i].source);
        if (success && i == 22) {
            add_static_source(checks, 1, U"goat_call_trace=0;");
            add_static_source(checks,
                              1,
                              U"if (goat_call_case22(-3)!=-3 || goat_call_trace!=1) return 108;");
        }
        destroy_arena(arena);
        if (!success)
            return false;
    }
    return true;
}

bool test_c_call_rejections(void) {
    arena_t *arena = create_arena(32);
    node_t *root = analyzed(arena,
                            U"const leaf=func(n){return n+1;};const other=func(n){return n-1;};"
                            U"const f=func(n){return leaf(n);};f(1);leaf(1.5);other(1);");
    ASSERT(root);
    c_module_t *module = create_c_module(arena, root);
    ASSERT(module->available_count == 4);
    const c_module_function_t *caller = NULL, *leaf = NULL, *real = NULL, *other = NULL;
    for (const c_module_function_t *entry = module->head; entry; entry = entry->next) {
        if (entry->function_id == 3)
            caller = entry;
        else if (entry->function_id == 2)
            other = entry;
        else if (entry->summary->parameter_types[0]->type == LATTICE_INTEGER)
            leaf = entry;
        else
            real = entry;
    }
    ASSERT(caller && leaf && real && other);
    function_summary_t summary = *caller->summary;
    c_generation_callee_t binding = {.summary = leaf->summary, .name = leaf->name};
    c_generation_result_t result = generate_c_function(&summary, caller->name, NULL, NULL);
    ASSERT(result.status == C_GENERATION_UNSUPPORTED && !result.source.data);
    binding.summary = real->summary;
    binding.name = real->name;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_UNSUPPORTED && !result.source.data);
    binding.summary = snapshot_function_summary(arena, leaf->summary);
    binding.name = leaf->name;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_OK);
    FREE_STRING(result.source);
    summary.c_calls = NULL;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_NOT_PROVEN && !result.source.data);
    summary = *caller->summary;
    c_call_t duplicate = {.next = summary.c_calls,
                          .site = summary.c_calls->site,
                          .target = other->summary};
    summary.c_calls = &duplicate;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_NOT_PROVEN && !result.source.data);
    duplicate.target = NULL;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_NOT_PROVEN && !result.source.data);
    duplicate.target = binding.summary;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_OK);
    FREE_STRING(result.source);
    summary = *caller->summary;
    binding.name = (string_view_t){U"goat_x;", 7};
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_INVALID_REQUEST && !result.source.data);
    binding.name = caller->name;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_INVALID_REQUEST && !result.source.data);
    binding.name = leaf->name;
    c_generation_callee_t collision = {.summary = other->summary, .name = leaf->name};
    binding.next = &collision;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_INVALID_REQUEST && !result.source.data);
    collision.summary = leaf->summary;
    collision.name = other->name;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_INVALID_REQUEST && !result.source.data);
    collision.name = leaf->name;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_OK);
    FREE_STRING(result.source);
    binding.next = NULL;
    function_summary_t changed = *leaf->summary;
    changed.status = FUNCTION_INCONCLUSIVE;
    binding.summary = &changed;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_NOT_PROVEN && !result.source.data);
    /* Even a matching target record must not cause implicit argument coercion. */
    changed = *leaf->summary;
    const lattice_element_t *parameter = make_real_element();
    changed.parameter_types = &parameter;
    c_call_t proof = {.site = summary.c_calls->site, .target = &changed};
    summary.c_calls = &proof;
    result = generate_c_function(&summary, caller->name, NULL, &binding);
    ASSERT(result.status == C_GENERATION_NOT_PROVEN && !result.source.data);
    destroy_arena(arena);

    const gchar_t *unsupported[] = {
        U"var leaf=func(n){return n;};const f=func(n){return leaf(n);};f(1);",
        U"const leaf=func(a,b){return a+b;};const f=func(n){return leaf(n);};f(1);",
        U"const leaf=func(n){return n;};const f=func(n){return leaf(n,1%n);};f(1);",
        U"const f=func(n){return min(n,\"x\");};f(1);",
        U"const f=func(n){return atan(n,\"x\");};f(1);"};
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); i++) {
        arena = create_arena(32);
        root = analyzed(arena, unsupported[i]);
        ASSERT(root);
        module = create_c_module(arena, root);
        for (const c_module_function_t *entry = module->head; entry; entry = entry->next)
            ASSERT(entry->function_id != (i == 3 || i == 4 ? 1 : 2));
        destroy_arena(arena);
    }
    return true;
}

bool test_nullable_export_order(void) {
    arena_t *arena = create_arena(32);
    node_t *root = analyzed(arena,
                            U"var k=input()==\"x\";"
                            U"const f=func(k,x){if(k)return x;return null;};"
                            U"const id=func(x){return x;};"
                            U"const unique=func(x){return x;};"
                            U"id(f(k,1));id(f(k,1.5));id(1);unique(f(k,2));");
    ASSERT(root);
    c_module_t *first = create_c_module(arena, root);
    function_summary_set_t *set = NULL;
    for (const c_module_function_t *entry = first->head; entry; entry = entry->next)
        if (entry->function_id == 2) {
            set = get_function_summaries(entry->summary->function);
            break;
        }
    ASSERT(set && set->head && set->head->next && set->head->next->next);
    c_module_output_t original = generate_c_module(arena, first);
    function_summary_t *previous = NULL;
    function_summary_t *current = set->head;
    set->tail = current;
    while (current) {
        function_summary_t *next = current->next;
        current->next = previous;
        previous = current;
        current = next;
    }
    set->head = previous;
    c_module_t *second = create_c_module(arena, root);
    c_module_output_t reordered = generate_c_module(arena, second);
    ASSERT(original.source.length == reordered.source.length
           && !MEMCMP(original.source.data, reordered.source.data, original.source.length));
    ASSERT(original.generated_count == reordered.generated_count && !original.omitted_count);
    size_t id_internal = 0, id_exported = 0, unique_exported = 0;
    for (const c_module_function_t *entry = second->head; entry; entry = entry->next) {
        if (entry->function_id == 2) {
            id_internal++;
            id_exported += reordered.exported[entry->id];
        } else if (entry->function_id == 3) {
            unique_exported += reordered.exported[entry->id];
        }
    }
    ASSERT(id_internal == 3 && id_exported == 1 && unique_exported == 1);
    FREE_STRING(original.source);
    FREE_STRING(reordered.source);
    destroy_arena(arena);
    return true;
}

bool test_nullable_storage_proof(void) {
    arena_t *arena = create_arena(32);
    node_t *root = analyzed(arena,
                            U"const a=func(k,x){var v=null;var out=null;"
                            U"if(k){v=x;out=v;}return out;};"
                            U"const b=func(k,x){var v=null;var out=null;if(k)v=x;"
                            U"{var v=x;if(k)v=null;out=v;}if(k)return v;return out;};"
                            U"a(true,7);a(false,7);b(true,7);b(false,7);");
    ASSERT(root);
    c_module_t *module = create_c_module(arena, root);
    ASSERT(module->count == 2 && module->available_count == 2);
    const lattice_element_t *domain = canonical_nullable_scalar(LATTICE_INTEGER);
    const function_summary_t *a = module->head->summary;
    size_t count = 0;
    for (const c_storage_binding_t *entry = a->c_storage; entry; entry = entry->next) {
        ASSERT(!entry->invalid && !entry->parameter && entry->domain == domain
               && entry->type == C_VALUE_NULLABLE_INT64);
        count++;
    }
    ASSERT(count == 2);
    bool found = false;
    for (const c_expression_proof_t *proof = a->c_expressions; proof; proof = proof->next) {
        if (proof->node->vtbl->type == NODE_VARIABLE && proof->type == C_VALUE_NULLABLE_INT64
            && proof->value_type == C_VALUE_INT64) {
            const declarator_t *declaration = ((const variable_t *)proof->node)->declarator;
            ASSERT(c_storage_type(a->c_storage, declaration) == C_VALUE_NULLABLE_INT64);
            found = true;
        }
    }
    ASSERT(found); /* Current integer fact does not change the wrapper's physical type. */

    const function_summary_t *b = module->head->next->summary;
    const declarator_t *shadow = NULL;
    count = 0;
    for (const c_storage_binding_t *entry = b->c_storage; entry; entry = entry->next) {
        ASSERT(entry->domain == domain && entry->type == C_VALUE_NULLABLE_INT64);
        if (entry->declaration->name.length == 1 && entry->declaration->name.data[0] == U'v') {
            if (shadow) {
                ASSERT(shadow != entry->declaration);
                ASSERT(c_storage_find(b->c_storage, shadow)
                       != c_storage_find(b->c_storage, entry->declaration));
            }
            shadow = entry->declaration;
            count++;
        }
    }
    ASSERT(count == 2);
    destroy_arena(arena);
    return true;
}

/** @brief Finds a diagnostic event by lexical name without relying on pointer order. */
static bool ownership_event(const function_summary_t *summary,
                            const gchar_t *name,
                            bool write,
                            native_ownership_kind_t kind) {
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next)
        if (event->declaration && event->write == write && event->fact.kind == kind
            && event->declaration->name.length == STRLEN(name)
            && !MEMCMP(event->declaration->name.data, name, STRLEN(name)))
            return true;
    return false;
}

bool test_native_ownership_proofs(void) {
    arena_t *arena = create_arena(32);
    node_t *root = analyzed(arena,
                            U"const f=func(k,s){var a=s+\"x\";var b=a;if(k)b=s;return a;};"
                            U"f(true,\"\");f(false,\"abc\");");
    ASSERT(root);
    c_module_t *module = create_c_module(arena, root);
    ASSERT(module->count == 1 && module->available_count == 1);
    const function_summary_t *summary = module->head->summary;
    ASSERT(ownership_event(summary, U"s", true, NATIVE_OWNERSHIP_BORROWED));
    ASSERT(ownership_event(summary, U"a", true, NATIVE_OWNERSHIP_EXCLUSIVE));
    ASSERT(ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_SHARED));
    ASSERT(ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_BORROWED));
    ASSERT(ownership_event(summary,
                           U"a",
                           false,
                           NATIVE_OWNERSHIP_EXCLUSIVE | NATIVE_OWNERSHIP_SHARED));
    const function_summary_t *snapshot = snapshot_function_summary(arena, summary);
    ASSERT(snapshot->c_ownership && snapshot->c_ownership != summary->c_ownership);
    string_value_t original = function_summary_to_string(summary),
                   copied = function_summary_to_string(snapshot);
    ASSERT(original.length == copied.length
           && !MEMCMP(original.data, copied.data, original.length));
    ASSERT(STRSTR(original.data, U"c-ownership=[")
           && STRSTR(original.data, U"may-share/allocation"));
    FREE_STRING(original);
    FREE_STRING(copied);
    destroy_arena(arena);
    return true;
}

bool test_native_composite_ownership(void) {
    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(
            U"const array=func(k){var a=[1,2];var b=a;if(k)b=null;return a;};\n"
            U"const object=func(k){var a={var p=1;};var b=a;if(k)b=null;return a;};\n"
            U"const bytes=func(k){var a=#0102;var b=a;if(k)b=null;return a;};\n"
            U"const borrow=func(a){var b=a;return b;};\n"
            U"array(true);array(false);object(true);object(false);bytes(true);bytes(false);\n"
            U"borrow([1]);borrow({var p=1;});borrow(#01);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    for (size_t row = 1; row <= 3; ++row) {
        analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = row};
        const analysis_event_t *event = find_analysis_event(collector, NULL, &query);
        ASSERT(event && !find_analysis_event(collector, event, &query));
        const function_summary_t *summary = event->function_summary;
        ASSERT(summary->c_support != FUNCTION_C_SUPPORTED);
        ASSERT(ownership_event(summary, U"a", true, NATIVE_OWNERSHIP_EXCLUSIVE));
        ASSERT(ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_SHARED));
        ASSERT(ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_NONE));
        ASSERT(ownership_event(summary,
                               U"a",
                               false,
                               NATIVE_OWNERSHIP_EXCLUSIVE | NATIVE_OWNERSHIP_SHARED));
    }
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = 4};
    size_t count = 0;
    for (const analysis_event_t *event = find_analysis_event(collector, NULL, &query); event;
         event = find_analysis_event(collector, event, &query)) {
        const function_summary_t *summary = event->function_summary;
        ASSERT(summary->c_support != FUNCTION_C_SUPPORTED);
        ASSERT(ownership_event(summary, U"a", true, NATIVE_OWNERSHIP_BORROWED));
        ASSERT(ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_BORROWED));
        ASSERT(!ownership_event(summary, U"b", true, NATIVE_OWNERSHIP_EXCLUSIVE));
        ++count;
    }
    /* Existing canonical signatures group byte arrays and other objects.
       Both concrete calls share that borrowed-object proof; do not alter type keys. */
    ASSERT(count == 2);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_native_retained_ownership(void) {
    /* Two aliases of one container do not duplicate its one retained slot. */
    native_ownership_identity_t child = {0};
    native_ownership_fact_t child_fact = {.kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                                          .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
                                          .identity = &child};
    native_ownership_edge_t edge = {.slot = {.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT, .index = 0},
                                    .fact = child_fact};
    native_ownership_identity_t container = {.edges = &edge};
    native_ownership_fact_t container_fact = {.kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                                              .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
                                              .identity = &container};
    native_ownership_binding_t a = {.fact = container_fact};
    native_ownership_binding_t b = {.next = &a, .fact = container_fact};
    abstract_state_t state = {.ownership = &b};
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_EXCLUSIVE);
    native_ownership_binding_t direct = {.next = &b, .fact = child_fact};
    state.ownership = &direct;
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_SHARED);
    state.ownership = &b;
    native_ownership_builder_t pending = {.edges = &edge, .valid = true};
    state.ownership_builder = &pending;
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_SHARED);
    state.ownership_builder = NULL;
    native_ownership_edge_t second = {.next = &edge,
                                      .slot = {.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT, .index = 1},
                                      .fact = child_fact};
    container.edges = &second;
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_SHARED);
    container.edges = &edge;
    native_ownership_edge_t nested = {.slot = {.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT},
                                      .fact = container_fact};
    native_ownership_identity_t outer = {.edges = &nested};
    native_ownership_binding_t root_binding = {
        .fact = {.kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                 .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
                 .identity = &outer}};
    state.ownership = &root_binding;
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_EXCLUSIVE);
    direct.next = &root_binding;
    state.ownership = &direct;
    ASSERT(native_ownership_effective(&state, child_fact).kind == NATIVE_OWNERSHIP_SHARED);

    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory,
                                    STATIC_STRING(U"const f=func(k){var a={var p=1;};var b=a;var "
                                                  U"arr=[a];if(k)b=null;var c=a;return arr;};\n"
                                                  U"f(true);f(false);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = 1};
    const analysis_event_t *item = find_analysis_event(collector, NULL, &query);
    ASSERT(item && !find_analysis_event(collector, item, &query));
    const function_summary_t *summary = item->function_summary;
    ASSERT(summary->c_support != FUNCTION_C_SUPPORTED);
    ASSERT(ownership_event(summary, U"arr", true, NATIVE_OWNERSHIP_EXCLUSIVE));
    ASSERT(ownership_event(summary, U"a", false, NATIVE_OWNERSHIP_SHARED));
    ASSERT(ownership_event(summary, U"c", true, NATIVE_OWNERSHIP_SHARED));
    bool retained = false;
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next)
        if (event->retained.kind == NATIVE_OWNERSHIP_SLOT_ELEMENT && event->retained.index == 0
            && event->fact.kind == NATIVE_OWNERSHIP_SHARED && event->allocation_site)
            retained = true;
    ASSERT(retained);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_native_symbolic_cycles(void) {
    const string_value_t sources[] = {
        STATIC_STRING(U"const pair=func(){var a=[null];var b=[a];a[0]=b;return 0;};\npair();"),
        STATIC_STRING(U"const pair=func(){var a=[null];var b=[a];a[0]=b;return 0;};\n"
                      U"const twice=func(){pair();pair();return 0;};\ntwice();"),
        STATIC_STRING(U"const pair=func(){var a=[null];var b=[a];a[0]=b;return 0;};\n"
                      U"const fixed=func(){for(var i=0;i<3;i++)pair();return 0;};\nfixed();"),
        STATIC_STRING(U"const pair=func(){var a=[null];var b=[a];a[0]=b;return 0;};\n"
                      U"const overflow=func(){for(var i=0;i<9223372036854775807;i++){"
                      U"pair();pair();}return 0;};\noverflow();")};
    const size_t expected[] = {2, 4, 6};
    for (size_t i = 0; i < 4; ++i) {
        /* Separate programs keep a prior unknown-effect top-level call from
           invalidating later function bindings before the tested invocation. */
        arena_t *arena = create_arena(32);
        parser_memory_t memory = {arena, arena, arena, arena};
        node_t *root = parse_analysis_test_program(&memory, sources[i]);
        ASSERT(root);
        options_t *options = create_options();
        analysis_collector_t *collector = create_analysis_collector(arena);
        ASSERT(!analyze(root, &memory, options, collector));
        analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = i ? 2 : 1};
        const analysis_event_t *item = find_analysis_event(collector, NULL, &query);
        ASSERT(item && !find_analysis_event(collector, item, &query));
        const function_summary_t *summary = item->function_summary;
        ASSERT(summary->c_cycle_budget_report && summary->c_cycle_budget_known == (i < 3));
        if (i < 3)
            ASSERT(summary->c_cycle_budget == expected[i]);
        if (!i) {
            ASSERT(summary->c_local_allocation_sites == 2 && summary->c_local_cycles.cyclic == 2);
            /* A truncated specialization graph cannot publish a finite estimate,
               even when the local witness was complete and unchanged. */
            function_summary_t copy = *summary;
            function_call_graph_t graph = {.arena = arena, .count = 1, .truncated = true};
            function_call_graph_node_t vertex = {.id = 1,
                                                 .summary = &copy,
                                                 .complete = true,
                                                 .graph = &graph};
            graph.head = graph.tail = &vertex;
            analyze_native_cycle_budgets(&graph);
            ASSERT(copy.c_cycle_budget_report && !copy.c_cycle_budget_known);
            graph.truncated = false;
            vertex.complete = false;
            analyze_native_cycle_budgets(&graph);
            ASSERT(!copy.c_cycle_budget_known);
        }
        destroy_options(options);
        destroy_arena(arena);
    }
    return true;
}

bool test_native_local_cycles(void) {
    native_ownership_identity_t a = {0}, b = {0}, child = {0}, leaf = {0};
    native_ownership_fact_t a_ref = {.identity = &a,
                                     .kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                                     .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION};
    native_ownership_fact_t b_ref = a_ref, child_ref = a_ref, leaf_ref = a_ref;
    b_ref.identity = &b;
    child_ref.identity = &child;
    leaf_ref.identity = &leaf;
    native_ownership_edge_t leaf_edge = {.fact = leaf_ref};
    child.edges = &leaf_edge;
    native_ownership_edge_t alias = {.fact = child_ref};
    native_ownership_edge_t retained = {.next = &alias, .fact = child_ref};
    native_ownership_edge_t back = {.next = &retained, .fact = a_ref};
    b.edges = &back;
    native_ownership_edge_t forward = {.fact = b_ref};
    native_ownership_overlay_t overlay = {.identity = &a, .edges = &forward};
    abstract_state_t state = {.ownership_overlay = &overlay};
    /* No lexical roots are needed: the cycle itself keeps the downstream graph alive. */
    native_cycle_evidence_t result = native_ownership_cycle_snapshot(&state);
    ASSERT(result.observed && !result.unknown && result.cyclic == 2 && result.retained == 4);

    native_ownership_edge_t self = {.fact = a_ref};
    overlay.edges = &self;
    result = native_ownership_cycle_snapshot(&state);
    ASSERT(result.cyclic == 1 && result.retained == 1 && !result.unknown);

    /* A second disconnected cycle and a shared descendant are counted once each. */
    native_ownership_edge_t other_self = {.next = &retained, .fact = b_ref};
    native_ownership_overlay_t other = {.identity = &b, .edges = &other_self};
    overlay.next = &other;
    result = native_ownership_cycle_snapshot(&state);
    ASSERT(result.cyclic == 2 && result.retained == 4 && !result.unknown);
    overlay.next = NULL;

    /* Remove the strong back edge; a diamond is not a cycle. */
    overlay.edges = &retained;
    result = native_ownership_cycle_snapshot(&state);
    ASSERT(!result.cyclic && !result.retained && !result.unknown);
    native_ownership_edge_t borrowed = {
        .fact = {.kind = NATIVE_OWNERSHIP_BORROWED, .origin = NATIVE_OWNERSHIP_ORIGIN_PARAMETER}};
    overlay.edges = &borrowed;
    ASSERT(native_ownership_cycle_snapshot(&state).unknown);

    /* Exhaustion must not turn a truncated graph into an acyclic proof. */
    native_ownership_identity_t chain[129] = {0};
    native_ownership_edge_t links[128] = {0};
    for (size_t i = 0; i < 128; ++i) {
        links[i].fact = a_ref;
        links[i].fact.identity = &chain[i + 1];
        chain[i].edges = &links[i];
    }
    overlay.identity = &chain[0];
    overlay.edges = chain[0].edges;
    ASSERT(native_ownership_cycle_snapshot(&state).unknown);
    return true;
}

bool test_native_slot_ownership(void) {
    native_ownership_identity_t child = {0};
    native_ownership_fact_t child_fact = {.identity = &child,
                                          .kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                                          .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION};
    native_ownership_edge_t original_edge = {.slot = {.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT},
                                             .fact = child_fact};
    native_ownership_identity_t container = {.edges = &original_edge};
    native_ownership_binding_t holder = {.fact = {.identity = &container,
                                                  .kind = NATIVE_OWNERSHIP_EXCLUSIVE,
                                                  .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION}};
    native_ownership_binding_t direct = {.next = &holder, .fact = child_fact};
    abstract_state_t original = {.ownership = &direct};
    abstract_state_t replaced = original;
    native_ownership_edge_t replacement = {.slot = original_edge.slot,
                                           .fact = {.kind = NATIVE_OWNERSHIP_NONE}};
    native_ownership_overlay_t overlay = {.identity = &container, .edges = &replacement};
    replaced.ownership_overlay = &overlay;
    ASSERT(native_ownership_edges(&original, &container) == &original_edge);
    ASSERT(native_ownership_edges(&replaced, &container) == &replacement);
    ASSERT(native_ownership_effective(&original, child_fact).kind == NATIVE_OWNERSHIP_SHARED);
    ASSERT(native_ownership_effective(&replaced, child_fact).kind == NATIVE_OWNERSHIP_EXCLUSIVE);
    /* Rebinding the only lexical receiver does not drop the operand-stack root. */
    direct.next = NULL;
    native_ownership_receiver_t pending = {.identity = &container, .valid = true};
    original.ownership_receiver = &pending;
    ASSERT(native_ownership_effective(&original, child_fact).kind == NATIVE_OWNERSHIP_SHARED);
    original.ownership_receiver = NULL;
    ASSERT(native_ownership_effective(&original, child_fact).kind == NATIVE_OWNERSHIP_EXCLUSIVE);

    arena_t *arena = create_arena(32);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(
            U"const f=func(){var a=[1];var b=[2];var arr=[a];var r=arr[0];"
            U"arr[0]=b;var old=a;old=null;r=null;var released=a;return released;};\nf();"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = 1};
    const analysis_event_t *item = find_analysis_event(collector, NULL, &query);
    ASSERT(item && !find_analysis_event(collector, item, &query));
    const function_summary_t *summary = item->function_summary;
    ASSERT(summary->c_support != FUNCTION_C_SUPPORTED);
    ASSERT(ownership_event(summary, U"r", true, NATIVE_OWNERSHIP_SHARED));
    ASSERT(ownership_event(summary, U"old", true, NATIVE_OWNERSHIP_SHARED));
    ASSERT(ownership_event(summary, U"released", true, NATIVE_OWNERSHIP_SHARED));
    bool slot_read = false, slot_write = false;
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next)
        if (event->slot_access && event->retained.kind == NATIVE_OWNERSHIP_SLOT_ELEMENT
            && event->retained.index == 0 && event->allocation_site) {
            slot_read |= !event->write;
            slot_write |= event->write;
        }
    ASSERT(slot_read && slot_write);
    /* An unknown-effect call can forget other test-program bindings. Analyze
       the join in its own program instead of depending on a previous call. */
    root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const g=func(k){var a=[1];var b=[2];var arr=[a];if(k)arr[0]=b;"
                      U"return a;};\ng(true);g(false);"));
    ASSERT(root);
    collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    item = find_analysis_event(collector, NULL, &query);
    ASSERT(item && !find_analysis_event(collector, item, &query));
    ASSERT(ownership_event(item->function_summary, U"a", false, NATIVE_OWNERSHIP_UNKNOWN));
    destroy_options(options);
    destroy_arena(arena);
    return true;
}
