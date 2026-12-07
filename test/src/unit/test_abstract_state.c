/**
 * @file test_abstract_state.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent current values, summaries, and joined states.
 */
#include "test_abstract_state.h"

#include "analysis/abstract_state.h"
#include "analysis/analysis.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "graph/declarations.h"
#include "test_macro.h"

#include <stdio.h>

static bool integer_is(const lattice_element_t *value, int64_t expected) {
    return value && value->type == LATTICE_INTEGER_CONSTANT
           && ((const integer_constant_element_t *)value)->value == expected;
}

static bool range_is(const lattice_element_t *value, int64_t min, int64_t max) {
    if (min == max) {
        return integer_is(value, min);
    }
    return value && value->type == LATTICE_INTEGER_RANGE
           && ((const integer_range_element_t *)value)->min == min
           && ((const integer_range_element_t *)value)->max == max;
}

static bool summary_is(abstract_state_t *state, declarator_t *decl, int64_t min, int64_t max) {
    flush_abstract_state(state);
    return range_is(decl->abstract_value, min, max);
}

bool test_abstract_state_clone_lifetimes() {
    /* All 24 destruction orders, including destruction before the first shared write. */
    for (int a = 0; a < 4; a++) {
        for (int b = 0; b < 4; b++) {
            if (b == a)
                continue;
            for (int c = 0; c < 4; c++) {
                if (c == a || c == b)
                    continue;
                int order[] = {a, b, c, 6 - a - b - c};
                arena_t *arena = create_arena(8);
                declarator_t decl = {.name = {U"x", 1}};
                abstract_state_t *states[4];
                states[0] = create_abstract_state(arena);
                ASSERT(!set_in_abstract_state(states[0],
                                              &decl,
                                              make_integer_constant_element(arena, 0)));
                states[1] = clone_abstract_state(states[0]);
                states[2] = clone_abstract_state(states[0]);
                states[3] = clone_abstract_state(states[1]);
                int64_t expected[4] = {0};
                for (int step = 0; step < 4; step++) {
                    destroy_abstract_state(states[order[step]]);
                    states[order[step]] = NULL;
                    for (int i = 0; i < 4; i++) {
                        if (!states[i])
                            continue;
                        ASSERT(integer_is(get_from_abstract_state(states[i], &decl), expected[i]));
                        ASSERT(summary_is(states[i], &decl, 0, expected[i]));
                        const lattice_element_t *old = set_in_abstract_state(
                            states[i],
                            &decl,
                            make_integer_constant_element(arena, 10 * (step + 1) + i));
                        ASSERT(integer_is(old, expected[i]));
                        expected[i] = 10 * (step + 1) + i;
                        for (int j = 0; j < 4; j++) {
                            if (states[j]) {
                                ASSERT(integer_is(get_from_abstract_state(states[j], &decl),
                                                  expected[j]));
                                ASSERT(summary_is(states[j], &decl, 0, expected[j]));
                            }
                        }
                    }
                }
                destroy_arena(arena);
            }
        }
    }
    return true;
}

bool test_abstract_state_many_declarations() {
    arena_t *arena = create_arena(8);
    declarator_t declarations[64] = {0};
    declarator_t extra = {0};
    abstract_state_t *original = create_abstract_state(arena);
    for (int i = 0; i < 64; i++) {
        ASSERT(!set_in_abstract_state(original,
                                      &declarations[i],
                                      make_integer_constant_element(arena, i)));
    }
    abstract_state_t *copy = clone_abstract_state(original);
    abstract_state_t *nested = clone_abstract_state(copy);
    for (int i = 63; i >= 0; i--) {
        abstract_state_t *target = i % 2 ? original : copy;
        ASSERT(integer_is(set_in_abstract_state(target,
                                                &declarations[i],
                                                make_integer_constant_element(arena, i + 100)),
                          i));
    }
    ASSERT(!set_in_abstract_state(copy, &extra, make_null_element()));
    ASSERT(abstract_state_contains(copy, &extra));
    ASSERT(!abstract_state_contains(original, &extra) && !abstract_state_contains(nested, &extra));
    ASSERT(!get_from_abstract_state(original, &extra));
    for (int i = 0; i < 64; i++) {
        ASSERT(
            integer_is(get_from_abstract_state(original, &declarations[i]), i + (i % 2 ? 100 : 0)));
        ASSERT(integer_is(get_from_abstract_state(copy, &declarations[i]), i + (i % 2 ? 0 : 100)));
        ASSERT(integer_is(get_from_abstract_state(nested, &declarations[i]), i));
        ASSERT(summary_is(original, &declarations[i], i, i + (i % 2 ? 100 : 0)));
        ASSERT(summary_is(copy, &declarations[i], i, i + (i % 2 ? 0 : 100)));
        ASSERT(summary_is(nested, &declarations[i], i, i));
    }
    destroy_abstract_state(original);
    destroy_abstract_state(copy);
    for (int i = 0; i < 64; i++) {
        ASSERT(integer_is(set_in_abstract_state(nested,
                                                &declarations[i],
                                                make_integer_constant_element(arena, -1)),
                          i));
        ASSERT(summary_is(nested, &declarations[i], -1, i));
    }
    destroy_abstract_state(nested);
    destroy_arena(arena);
    return true;
}

bool test_abstract_state_join_isolation() {
    arena_t *arena = create_arena(8);
    declarator_t decl = {.name = {U"x", 1}};
    abstract_state_t *base = create_abstract_state(arena);
    base->collector = create_analysis_collector(arena);
    set_in_abstract_state(base, &decl, make_integer_constant_element(arena, 0));
    abstract_state_t *left = clone_abstract_state(base);
    abstract_state_t *right = clone_abstract_state(base);
    set_in_abstract_state(left, &decl, make_integer_constant_element(arena, 1));
    set_in_abstract_state(left, &decl, make_integer_constant_element(arena, 5));
    set_in_abstract_state(right, &decl, make_integer_constant_element(arena, 2));
    set_in_abstract_state(right, &decl, make_integer_constant_element(arena, 4));
    abstract_state_t *joined = join_abstract_states(left, right);
    abstract_state_t *reversed = join_abstract_states(right, left);
    ASSERT(range_is(get_from_abstract_state(joined, &decl), 4, 5));
    ASSERT(range_is(get_from_abstract_state(reversed, &decl), 4, 5));
    ASSERT(summary_is(joined, &decl, 0, 5) && summary_is(reversed, &decl, 0, 5));
    ASSERT(integer_is(get_from_abstract_state(left, &decl), 5));
    ASSERT(integer_is(get_from_abstract_state(right, &decl), 4));
    ASSERT(integer_is(get_from_abstract_state(base, &decl), 0));
    ASSERT(summary_is(left, &decl, 0, 5) && summary_is(right, &decl, 0, 4));
    ASSERT(summary_is(base, &decl, 0, 0));
    collect_joined_abstract_state(joined, &decl.base);
    analysis_event_query_t query = {.kind = ANALYSIS_STATE_JOIN, .declarator = &decl};
    const analysis_event_t *event = find_last_analysis_event(base->collector, &query);
    ASSERT(event && range_is(event->value, 4, 5));
    abstract_state_t *clone = clone_abstract_state(joined);
    set_in_abstract_state(joined, &decl, make_integer_constant_element(arena, 9));
    ASSERT(range_is(get_from_abstract_state(clone, &decl), 4, 5));
    ASSERT(summary_is(clone, &decl, 0, 5) && summary_is(joined, &decl, 0, 9));
    set_in_abstract_state(left, &decl, make_integer_constant_element(arena, 20));
    ASSERT(summary_is(joined, &decl, 0, 9) && summary_is(reversed, &decl, 0, 5));
    destroy_abstract_state(base);
    destroy_abstract_state(left);
    destroy_abstract_state(right);
    destroy_abstract_state(joined);
    destroy_abstract_state(reversed);
    ASSERT(range_is(set_in_abstract_state(clone, &decl, make_integer_constant_element(arena, 6)),
                    4,
                    5));
    ASSERT(summary_is(clone, &decl, 0, 6));
    ASSERT(range_is(event->value, 4, 5));
    destroy_abstract_state(clone);
    destroy_arena(arena);
    return true;
}

bool test_abstract_state_clone_metadata() {
    arena_t *arena = create_arena(8);
    abstract_state_t *state = create_abstract_state(arena);
    ASSERT(!clone_abstract_state(NULL));
    ASSERT(!join_abstract_states(NULL, state) && !join_abstract_states(state, NULL));
    destroy_abstract_state(NULL);
    state->collector = create_analysis_collector(arena);
    const lattice_element_t *returned = make_integer_element();
    state->return_value = &returned;
    state->control_flow = FLOW_RETURN;
    abstract_state_t *copy = clone_abstract_state(state);
    ASSERT(copy->control_flow == FLOW_RETURN);
    ASSERT(copy->collector == state->collector && copy->arena == arena);
    ASSERT(copy->return_value == &returned);
    copy->control_flow = FLOW_NORMAL;
    copy->return_value = NULL;
    ASSERT(state->control_flow == FLOW_RETURN && state->return_value == &returned);
    ASSERT(state->collector->count == 0);
    destroy_abstract_state(state);
    destroy_abstract_state(copy);
    destroy_arena(arena);
    return true;
}

bool test_abstract_state_branch_program() {
    arena_t *arena = create_arena(8);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory,
                                    STATIC_STRING(U"const choose = func() { return pi; };\n"
                                                  U"var x = 0;\n"
                                                  U"if (choose()) { x = 1; } else { x = x + 2; }\n"
                                                  U"var y = x;\n"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    analysis_event_query_t query = {.kind = ANALYSIS_STATE_JOIN, .row = 3};
    const analysis_event_t *event = find_analysis_event(collector, NULL, &query);
    while (event && !range_is(event->value, 1, 2)) {
        event = find_analysis_event(collector, event, &query);
    }
    ASSERT(event && event->declarator->name.length == 1 && event->declarator->name.data[0] == U'x');
    query = (analysis_event_query_t){.kind = ANALYSIS_DECLARATION_SUMMARY,
                                     .declarator = event->declarator};
    const analysis_event_t *summary = find_last_analysis_event(collector, &query);
    ASSERT(summary && range_is(summary->value, 0, 2));
    query = (analysis_event_query_t){.kind = ANALYSIS_DECLARATION_SUMMARY, .row = 4};
    summary = find_last_analysis_event(collector, &query);
    ASSERT(summary && range_is(summary->value, 1, 2));
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_abstract_state_loop_widening() {
    arena_t *arena = create_arena(8);
    declarator_t counter = {.name = {U"i", 1}};
    declarator_t invariant = {.name = {U"n", 1}};
    abstract_state_t *head = create_abstract_state(arena);
    set_in_abstract_state(head, &counter, make_integer_constant_element(arena, 0));
    set_in_abstract_state(head, &invariant, make_integer_constant_element(arena, 10));
    abstract_state_t *back = clone_abstract_state(head);
    set_in_abstract_state(back, &counter, make_integer_constant_element(arena, 1));
    bool stable = true;
    abstract_state_t *wide = widen_loop_state(head, back, (loop_counter_t){0}, &stable);
    ASSERT(!stable && get_from_abstract_state(wide, &counter)->type == LATTICE_INTEGER);
    ASSERT(integer_is(get_from_abstract_state(wide, &invariant), 10));
    ASSERT(integer_is(get_from_abstract_state(head, &counter), 0));
    ASSERT(integer_is(get_from_abstract_state(back, &counter), 1));
    abstract_state_t *fixed = widen_loop_state(wide, back, (loop_counter_t){0}, &stable);
    ASSERT(stable && get_from_abstract_state(fixed, &counter)->type == LATTICE_INTEGER);
    set_in_abstract_state(back, &counter, make_string_element());
    abstract_state_t *changed = widen_loop_state(wide, back, (loop_counter_t){0}, &stable);
    ASSERT(!stable && get_from_abstract_state(changed, &counter)->type == LATTICE_NOT_NULL);
    back->control_flow = FLOW_RETURN;
    abstract_state_t *returned = widen_loop_state(head, back, (loop_counter_t){0}, &stable);
    ASSERT(stable && integer_is(get_from_abstract_state(returned, &counter), 0));
    destroy_abstract_state(head);
    destroy_abstract_state(back);
    destroy_abstract_state(wide);
    destroy_abstract_state(fixed);
    destroy_abstract_state(changed);
    destroy_abstract_state(returned);
    destroy_arena(arena);
    return true;
}

bool test_abstract_allocation_identity() {
    arena_t *arena = create_arena(8);
    declarator_t a = {0}, alias = {0}, b = {0};
    abstract_state_t *head = create_abstract_state(arena);
    const lattice_element_t *object = make_user_defined_object_element();
    const allocation_identity_t *first = create_allocation_identity(arena, &a.base);
    const allocation_identity_t *other = create_allocation_identity(arena, &b.base);
    set_in_abstract_state(head, &a, object);
    record_binding_identity(head, &a, first);
    set_in_abstract_state(head, &alias, object);
    record_binding_identity(head, &alias, get_binding_identity(head, &a));
    set_in_abstract_state(head, &b, object);
    record_binding_identity(head, &b, other);
    ASSERT(first != other && get_binding_identity(head, &alias) == first);

    abstract_state_t *branch = clone_abstract_state(head);
    const allocation_identity_t *again = create_allocation_identity(arena, &a.base);
    ASSERT(again != first);
    record_binding_identity(branch, &a, again);
    ASSERT(get_binding_identity(head, &a) == first);
    set_in_abstract_state(branch, &b, object);
    ASSERT(!get_binding_identity(branch, &b) && get_binding_identity(head, &b) == other);
    bool stable;
    abstract_state_t *joined = widen_loop_state(head, branch, (loop_counter_t){0}, &stable);
    ASSERT(!stable && !get_binding_identity(joined, &a));
    ASSERT(get_binding_identity(joined, &alias) == first && !get_binding_identity(joined, &b));
    branch->control_flow = FLOW_RETURN;
    abstract_state_t *continuing = join_abstract_states(head, branch);
    ASSERT(get_binding_identity(continuing, &a) == first);
    forget_abstract_values(continuing);
    ASSERT(!get_binding_identity(continuing, &a) && get_binding_identity(head, &a) == first);

    destroy_abstract_state(continuing);
    destroy_abstract_state(joined);
    destroy_abstract_state(branch);
    destroy_abstract_state(head);
    destroy_arena(arena);
    return true;
}

bool test_object_identity_program() {
    arena_t *arena = create_arena(8);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"var a={var x=1;}; var alias=(a); var b={var x=1;}; var copy=null;"
                      U"copy=a; a=a; var published=[alias];"));
    ASSERT(root);
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    declarator_t *a = (declarator_t *)get_node_child(get_node_child(root, 0), 0);
    declarator_t *alias = (declarator_t *)get_node_child(get_node_child(root, 1), 0);
    declarator_t *b = (declarator_t *)get_node_child(get_node_child(root, 2), 0);
    declarator_t *copy = (declarator_t *)get_node_child(get_node_child(root, 3), 0);
    for (int pass = 0; pass < 2; ++pass) {
        abstract_state_t *state = create_abstract_state(arena);
        for (size_t i = 0; i < get_node_child_count(root); ++i) {
            node_t *stmt = get_node_child(root, i);
            if (pass)
                visit_reachable_node(stmt, &state, NULL);
            else
                execute_node(stmt, state, arena);
            if (i == 5) {
                const allocation_identity_t *id = get_binding_identity(state, a);
                ASSERT(id && get_binding_identity(state, alias) == id
                       && get_binding_identity(state, copy) == id);
                ASSERT(get_binding_identity(state, b) && get_binding_identity(state, b) != id);
            }
        }
        ASSERT(!get_binding_identity(state, a) && !get_binding_identity(state, alias));
        ASSERT(!get_binding_identity(state, copy) && get_binding_identity(state, b));
        destroy_abstract_state(state);
    }
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_object_identity_boundaries() {
    arena_t *arena = create_arena(8);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"var a={}; var b={}; var joined=a; if(input()) joined=b;"
                      U"var repeated=null; for(v in [1,2]) repeated={};"
                      U"const make=func(){return {};}; var result=make();"
                      U"var callback=input()?func(x){}:func(x){}; callback(a);"));
    ASSERT(root);
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    abstract_state_t *state = create_abstract_state(arena);
    const size_t observations[][2] = {{3, 2}, {5, 4}, {7, 7}, {9, 0}};
    size_t next = 0;
    for (size_t i = 0; i < get_node_child_count(root); ++i) {
        execute_node(get_node_child(root, i), state, arena);
        /* Observe each loss immediately, before a later call could also invalidate it. */
        if (next < 4 && i == observations[next][0]) {
            size_t declaration = observations[next++][1];
            const node_t *binding = get_node_child(get_node_child(root, declaration), 0);
            ASSERT(!get_binding_identity(state, (const declarator_t *)binding));
        }
    }
    ASSERT(next == 4);
    destroy_abstract_state(state);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}
