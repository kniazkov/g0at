/** @file test_function_effects.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Capture identity, snapshots, and conservative fallback.
 */
#include "test_function_effects.h"

#include "analysis/analysis.h"
#include "analysis/function_effects.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "goat/unicode.h"
#include "graph/common_methods.h"
#include "graph/expression.h"
#include "graph/member_access.h"
#include "graph/variable.h"
#include "lib/memory/allocate.h"
#include "test_macro.h"

#include <stdio.h>

bool test_function_effect_captures() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(
            U"var outer=1;\nconst f=func(n){outer=n;outer++;print(n);return input();};f(1);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY};
    const analysis_event_t *event = find_analysis_event(collector, NULL, &query);
    ASSERT(event && !find_analysis_event(collector, event, &query));
    const function_summary_t *snapshot = event->function_summary;
    ASSERT(snapshot->effects
           == (FUNCTION_EFFECT_EXTERNAL_READ | FUNCTION_EFFECT_EXTERNAL_WRITE
               | FUNCTION_EFFECT_OUTPUT | FUNCTION_EFFECT_UNKNOWN));
    ASSERT(snapshot->c_support == FUNCTION_C_UNSUPPORTED);
    ASSERT(snapshot->has_calls);
    ASSERT(snapshot->direct_effects
           == (FUNCTION_EFFECT_EXTERNAL_READ | FUNCTION_EFFECT_EXTERNAL_WRITE));
    const function_capture_t *outer = snapshot->captures;
    ASSERT(outer && outer->access == (FUNCTION_CAPTURE_READ | FUNCTION_CAPTURE_WRITE));
    ASSERT(outer->name.length == 5 && !MEMCMP(outer->name.data, U"outer", 5));
    const function_capture_t *print =
        find_function_capture(snapshot, get_builtin_declarator(), (string_view_t){U"print", 5});
    const function_capture_t *input =
        find_function_capture(snapshot, get_builtin_declarator(), (string_view_t){U"input", 5});
    ASSERT(print && input && print != input);
    ASSERT(print->access == FUNCTION_CAPTURE_READ && input->access == FUNCTION_CAPTURE_READ);
    ASSERT(!input->next);
    ASSERT(!find_function_capture(snapshot, outer->declarator, (string_view_t){U"print", 5}));
    function_summary_t *live = get_function_summaries(event->node)->head;
    ASSERT(live->captures != snapshot->captures);
    string_value_t before = analysis_collector_to_text(collector);
    ASSERT(STRSTR(before.data, U"outer@1.1:read|write"));
    ASSERT(STRSTR(before.data, U"print@0.0:read,input@0.0:read"));
    live->captures->access = 0;
    reset_function_summary(live);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_UNKNOWN && !live->captures && !live->has_calls);
    analyze_function_direct_effects(root);
    ASSERT(live->captures && live->captures->access == outer->access);
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    string_value_t after = analysis_collector_to_text(collector);
    ASSERT(!STRCMP(before.data, after.data));
    FREE_STRING(before);
    FREE_STRING(after);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_function_effect_unknown() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, STATIC_STRING(U"const f=func(n){return n;};f(1);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY};
    const analysis_event_t *event = find_analysis_event(collector, NULL, &query);
    ASSERT(event && event->function_summary->direct_effects == FUNCTION_EFFECT_NONE);
    function_summary_t *live = get_function_summaries(event->node)->head;
    node_t *ret = get_node_child(get_node_child(event->node, 1), 0);
    node_vtbl_t *original = ret->vtbl;
    node_vtbl_t future = *original;
    future.type = (node_type_t)999;
    ret->vtbl = &future;
    analyze_function_direct_effects(root);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_NONE);
    future.collect_direct_effects = unknown_direct_effects;
    analyze_function_direct_effects(root);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_UNKNOWN);
    future.collect_direct_effects = NULL;
    analyze_function_direct_effects(root);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_UNKNOWN);
    ret->vtbl = original;
    variable_t *variable = (variable_t *)get_node_child(ret, 0);
    declarator_t *decl = variable->declarator;
    variable->declarator = NULL;
    analyze_function_direct_effects(root);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_UNKNOWN);
    variable->declarator = decl;
    analyze_function_direct_effects(root);
    ASSERT(live->direct_effects == FUNCTION_EFFECT_NONE);
    ASSERT(event->function_summary->direct_effects == FUNCTION_EFFECT_NONE);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_parameter_field_writes() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory,
                                    STATIC_STRING(U"const set=func(a,b){a.x=2;b.y=true;a.x=3;};"
                                                  U"var o={var x=0;var y=0;};set(o,o);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_FUNCTION_SUMMARY, .row = 1};
    const analysis_event_t *event = find_analysis_event(collector, NULL, &query);
    ASSERT(event && event->function_summary->field_write_count == 3);
    const function_summary_t *snapshot = event->function_summary;
    const parameter_field_write_t *writes = snapshot->field_writes;
    ASSERT(snapshot->effects != FUNCTION_EFFECT_NONE);
    ASSERT(writes[0].parameter_index == 0 && writes[1].parameter_index == 1
           && writes[2].parameter_index == 0);
    ASSERT(writes[0].member->name.data[0] == U'x' && writes[1].member->name.data[0] == U'y'
           && writes[2].member->name.data[0] == U'x');
    ASSERT(integer_literal_value(writes[0].literal) == 2
           && writes[1].literal->vtbl->type == NODE_TRUE
           && integer_literal_value(writes[2].literal) == 3);
    function_summary_t *live = get_function_summaries(event->node)->head;
    ASSERT(live->field_writes != writes);
    reset_function_summary(live);
    ASSERT(!live->field_writes && !live->field_write_count && snapshot->field_write_count == 3);
    string_value_t unsupported[] = {
        STATIC_STRING(U"const f=func(p){if(input()){p.x=1;}};f({});"),
        STATIC_STRING(U"const f=func(p){if(input()){return;}p.x=1;};f({});"),
        STATIC_STRING(U"const f=func(p){p.x=1;print(0);};f({});"),
        STATIC_STRING(U"const f=func(p){p.x=1;p={};};f({});"),
        STATIC_STRING(U"const f=func(p){p[\"x\"]=1;};f({});"),
        STATIC_STRING(U"const f=func(p){p.x=p.y;};f({});"),
    };
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); ++i) {
        root = parse_analysis_test_program(&memory, unsupported[i]);
        ASSERT(root);
        collector = create_analysis_collector(arena);
        ASSERT(!analyze(root, &memory, options, collector));
        event = find_analysis_event(collector, NULL, &query);
        ASSERT(event && !event->function_summary->field_writes
               && !event->function_summary->field_write_count);
    }
    destroy_options(options);
    destroy_arena(arena);
    return true;
}
