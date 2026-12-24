/** @file test_function_analysis.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Known callables, branch effects, and evaluation limits.
 */
#include "test_function_analysis.h"

#include "analysis/abstract_state.h"
#include "analysis/analysis.h"
#include "analysis/comparison.h"
#include "analysis/function_call.h"
#include "analysis/function_targets.h"
#include "analysis/lattice.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "lib/strings/string_ext.h"
#include "resources/messages.h"
#include "test_macro.h"

#include <stdio.h>
#include <string.h>

bool test_function_lattice() {
    arena_t *arena = create_arena(8);
    node_t a = {0}, b = {0};
    const lattice_element_t *first = make_known_function_element(arena, &a, NULL);
    const lattice_element_t *same = make_known_function_element(arena, &a, NULL);
    const lattice_element_t *other = make_known_function_element(arena, &b, NULL);
    ASSERT(lattice_truth(first) == ABSTRACT_TRUE);
    ASSERT(lattice_join(arena, first, same) == first);
    ASSERT(lattice_join(arena, first, make_bottom_element()) == first);
    ASSERT(lattice_join(arena, make_bottom_element(), first) == first);
    const lattice_element_t *pair = lattice_join(arena, first, other);
    ASSERT(pair->type == LATTICE_FUNCTION_SET);
    ASSERT(lattice_equal(pair, lattice_join(arena, other, same)));
    ASSERT(lattice_equal(pair, lattice_join(arena, pair, same)));
    ASSERT(lattice_truth(pair) == ABSTRACT_TRUE);
    ASSERT(lattice_meet(arena, pair, first) == first);
    ASSERT(lattice_join(arena, pair, make_function_element())->type == LATTICE_FUNCTION);
    ASSERT(lattice_meet(arena, pair, make_function_element()) == pair);
    node_t extra[FUNCTION_TARGET_LIMIT] = {0};
    const lattice_element_t *full = pair;
    for (size_t i = 0; i < FUNCTION_TARGET_LIMIT - 2; ++i)
        full = lattice_join(arena, full, make_known_function_element(arena, &extra[i], NULL));
    ASSERT(full->type == LATTICE_FUNCTION_SET);
    ASSERT(((const function_targets_t *)full)->count == FUNCTION_TARGET_LIMIT);
    ASSERT(lattice_equal(lattice_meet(arena, full, pair), pair));
    ASSERT(lattice_equal(lattice_join(arena, full, pair), full));
    const lattice_element_t *next =
        make_known_function_element(arena, &extra[FUNCTION_TARGET_LIMIT - 2], NULL);
    ASSERT(lattice_join(arena, full, next)->type == LATTICE_FUNCTION);
    ASSERT(lattice_meet(arena, full, next)->type == LATTICE_BOTTOM);
    ASSERT(lattice_join(arena, first, make_function_element())->type == LATTICE_FUNCTION);
    ASSERT(lattice_join(arena, make_function_element(), first)->type == LATTICE_FUNCTION);
    ASSERT(lattice_meet(arena, first, same) == first);
    ASSERT(lattice_meet(arena, first, other)->type == LATTICE_BOTTOM);
    ASSERT(lattice_meet(arena, first, make_function_element()) == first);
    ASSERT(lattice_meet(arena, make_function_element(), first) == first);
    ASSERT(lattice_meet(arena, first, make_top_element()) == first);
    ASSERT(lattice_meet(arena, make_not_null_element(), first) == first);
    ASSERT(lattice_compare(first, same, COMPARE_EQUAL)->type == LATTICE_BOOLEAN);
    ASSERT(lattice_compare(first, make_integer_element(), COMPARE_EQUAL)->type == LATTICE_FALSE);
    ASSERT(lattice_compare(first, same, COMPARE_LESS)->type == LATTICE_BOTTOM);
    destroy_arena(arena);
    return true;
}

bool test_function_call_budget() {
    arena_t *arena = create_arena(8);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"var f=func(){return 7;}; var g=func(){return 9;};"));
    ASSERT(root);
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    node_t *declaration = get_node_child(get_node_child(root, 0), 0);
    node_t *function = get_node_child(declaration, 0);
    abstract_state_t *state = create_abstract_state(arena);
    const lattice_element_t *value = calculate_node(function, state, arena);
    *state->call_budget = 1;
    abstract_state_t *clone = clone_abstract_state(state);
    const lattice_element_t *result = interpret_function_call(value, NULL, 0, clone);
    ASSERT(result->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)result)->value == 7);
    ASSERT(*state->call_budget == 0);
    /* Exhaustion leaves both a normal and an exceptional continuation. */
    abstract_handler_t caught = {0};
    state->handler = &caught;
    result = interpret_function_call(value, NULL, 0, state);
    ASSERT(result->type == LATTICE_TOP);
    ASSERT(state->control_flow == FLOW_NORMAL && !state->call_frame && !state->return_value);
    ASSERT(caught.state && caught.state->control_flow == FLOW_NORMAL);
    ASSERT(caught.value && caught.value->type == LATTICE_TOP);
    destroy_abstract_state(caught.state);
    state->handler = NULL;
    node_t *other = get_node_child(get_node_child(get_node_child(root, 1), 0), 0);
    const lattice_element_t *targets =
        lattice_join(arena, value, calculate_node(other, state, arena));
    *state->call_budget = 1;
    result = interpret_function_call(targets, NULL, 0, state);
    ASSERT(result->type == LATTICE_TOP && *state->call_budget == 0);
    ASSERT(state->control_flow == FLOW_NORMAL && !state->call_frame && !state->return_value);
    *state->call_budget = 2;
    result = interpret_function_call(targets, NULL, 0, state);
    ASSERT(lattice_equal(result,
                         lattice_join(arena,
                                      make_integer_constant_element(arena, 7),
                                      make_integer_constant_element(arena, 9))));
    ASSERT(*state->call_budget == 0);
    destroy_abstract_state(clone);
    destroy_abstract_state(state);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_function_call_state() {
    arena_t *arena = create_arena(8);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"var x=0;\nvar f=func(c){if(c){x=2;return 10;}x=4;return 20;};\n"
                      U"var a=f(pi);\nvar y=x;\nvar b=f(true);\nvar z=x;\n"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_VALUE_WRITE, .row = 4};
    const analysis_event_t *event = find_last_analysis_event(collector, &query);
    ASSERT(event && event->value->type == LATTICE_INTEGER_RANGE);
    const integer_range_element_t *range = (const integer_range_element_t *)event->value;
    ASSERT(range->min == 2 && range->max == 4);
    query.row = 6;
    event = find_last_analysis_event(collector, &query);
    ASSERT(event && event->value->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)event->value)->value == 2);
    query.kind = ANALYSIS_UNREACHABLE;
    query.row = 2;
    ASSERT(!find_analysis_event(collector, NULL, &query));
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

/* Record source-body pointers before optimization can remove or replace syntax.
 * They remain owned by the graph arena, and their proof must not change. */
static void
collect_function_bodies(node_t *node, node_t **functions, size_t capacity, size_t *count) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        if (*count < capacity)
            functions[*count] = node;
        ++*count;
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        collect_function_bodies(get_node_child(node, i), functions, capacity, count);
}

bool test_function_parent_independence() {
    const struct {
        const gchar_t *source;
        const char *proofs;
    } cases[] = {
        {U"var x=1;const f=func(){return x;};", "0"},
        {U"var x=1;const f=func(){x=2;};", "0"},
        {U"var x=1;const f=func(){x+=2;++x;return x++;};", "0"},
        {U"const x=7;const f=func(){return x;};println(f());", "0"},
        {U"const x=7;const f=func(){return func(){return func(){return x;};};};", "000"},
        {U"const f=func(){const x=7;return func(){return func(){return x;};};};", "100"},
        {U"const f=func(x){return func(){return x;};};println(f(5)());", "10"},
        {U"const x=7;const f=func(){if(false){const g=func(){return x;};}return 0;};", "00"},
        {U"const x=7;const f=func(){return 0;const g=func(){return x;};};", "00"},
        {U"const f=func(){println(arguments[0]);return __main__;};", "1"},
        {U"const println=func(x){return x;};const f=func(){return println(7);};", "10"},
        {U"var x=1;const f=func(x){return x;};", "1"},
        {U"var x=1;const f=func(){var x=2;return func(){return x;};};", "10"},
        {U"const f=func(println){return println(1);};", "1"},
        {U"const f=func(){x=1;return x;};", "1"},
        {U"const f=func(){return missing;};", "0"},
        {U"const f=func(){return func(){return missing;};};", "00"},
        {U"const p={public x=1;};const o=p -> {public f=func(){return x;};};", "0"},
        {U"const f=func(){for(x in [1]){println(x);}return 0;};", "1"},
        {U"const f=func(){try throw 1;catch(e) return func(){return e;};};", "10"},
        {U"const f=func(){return 1;};const g=func(){return f();};", "10"},
        {U"const f=func(){return 1;};const g=func(){return 2;};", "11"}};

    ASSERT(!function_has_parent_independence(NULL));
    node_t empty = {0};
    ASSERT(!function_has_parent_independence(&empty));
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        for (size_t optimized = 0; optimized < 2; ++optimized) {
            arena_t *arena = create_arena(8);
            parser_memory_t memory = {arena, arena, arena, arena};
            node_t *root = parse_analysis_test_program(
                &memory,
                (string_value_t){.data = cases[i].source, .length = STRLEN(cases[i].source)});
            ASSERT(root);
            ASSERT(!function_has_parent_independence(root));
            node_t *functions[8] = {0};
            size_t count = 0;
            collect_function_bodies(root, functions, 8, &count);
            ASSERT(count == strlen(cases[i].proofs) && count <= 8);
            for (size_t j = 0; j < count; ++j)
                ASSERT(!function_has_parent_independence(functions[j]));
            options_t *options = create_options();
            options->optimization_level = optimized ? OPTIMIZATION_ALL : OPTIMIZATION_NONE;
            options->enable_warnings = false;
            ASSERT(!analyze(root, &memory, options, NULL));
            for (size_t j = 0; j < count; ++j) {
                bool expected = cases[i].proofs[j] == '1';
                if (function_has_parent_independence(functions[j]) != expected)
                    fprintf(stderr,
                            "parent proof case %zu body %zu optimized=%zu expected=%d\n",
                            i,
                            j,
                            optimized,
                            expected);
                ASSERT(function_has_parent_independence(functions[j]) == expected);
                // Lexical proof must not change generic analysis flag events.
                ASSERT(!(functions[j]->flags
                         & ~(NODE_FLAG_UNREACHABLE | NODE_FLAG_PURE | NODE_FLAG_C_COMPATIBLE)));
            }
            destroy_options(options);
            destroy_arena(arena);
        }
    }
    return true;
}

/** Admission diagnostics use bound identities, not names or optimization rewrites. */
bool test_process_entry_analysis() {
    const struct {
        const gchar_t *source;
        const gchar_t *diagnostic_at;
    } cases[] = {
        {U"const x=1;const bad=func(){println(x);};\nProcess.create(bad);", U"Process.create(bad)"},
        {U"const x=1;const bad=func(){return func(){return x;};};\nProcess.create(bad);",
         U"Process.create(bad)"},
        {U"const x=1;const bad=func(){return x;};const alias=bad;const "
         U"P=Process;\nP.create((alias));",
         U"P.create((alias))"},
        {U"const x=1;\nProcess.create(func(){return x;});", U"Process.create(func(){return x;})"},
        {U"const f=func(){return 1;};Process.create(f);", NULL},
        {U"const f=func(){const x=1;return func(){return x;};};Process.create(f);", NULL},
        {U"Process.create(\"child.goat\");", NULL},
        {U"const x=1;const bad=func(){return x;};const good=func(){return 1;};const "
         U"funcs=[bad,good];Process.create(funcs[input()]);",
         NULL},
        {U"const x=1;const bad=func(){return x;};bad();", NULL},
        {U"const x=1;const bad=func(){return x;};const p={public create=func(f){return "
         U"f();};};p.create(bad);",
         NULL},
        {U"const x=1;const bad=func(){return x;};const Process={public create=func(f){return "
         U"f();};};Process.create(bad);",
         NULL},
        {U"const x=1;const bad=func(){return x;};const f=func(Process){Process.create(bad);};",
         NULL},
        {U"const x=1;const bad=func(){return x;};const p={public Process={public "
         U"create=func(f){return f();};};};const o=p -> {public f=func(){Process.create(bad);};};",
         NULL},
        {U"const x=1;const bad=func(){return x;};const f=func(){const bad=func(){return "
         U"2;};Process.create(bad);};",
         NULL}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        for (size_t optimized = 0; optimized < 2; ++optimized) {
            arena_t *arena = create_arena(16);
            parser_memory_t memory = {arena, arena, arena, arena};
            node_t *root = parse_analysis_test_program(
                &memory,
                (string_value_t){cases[i].source, STRLEN(cases[i].source), false});
            ASSERT(root);
            options_t *options = create_options();
            options->enable_warnings = false;
            options->optimization_level = optimized ? OPTIMIZATION_ALL : OPTIMIZATION_NONE;
            compilation_error_t *error = analyze(root, &memory, options, NULL);
            if (cases[i].diagnostic_at) {
                ASSERT(error && error->severity == ERROR && !error->next);
                const gchar_t *message = get_messages()->process_entry_requires_independence;
                ASSERT(
                    string_view_equals(error->message, (string_view_t){message, STRLEN(message)}));
                const gchar_t *expected = STRSTR(cases[i].source, cases[i].diagnostic_at);
                ASSERT(expected && error->position && error->position->begin);
                ASSERT(error->position->begin->offset == (size_t)(expected - cases[i].source));
            } else {
                if (error)
                    fprintf(stderr,
                            "unexpected process entry diagnosis in case %zu optimized=%zu\n",
                            i,
                            optimized);
                ASSERT(!error);
            }
            destroy_options(options);
            destroy_arena(arena);
        }
    }
    return true;
}
