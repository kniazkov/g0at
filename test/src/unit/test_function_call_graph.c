/** @file test_function_call_graph.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Source-to-collector checks for specialization call dependencies.
 */
#include "test_function_call_graph.h"

#include "analysis/analysis.h"
#include "analysis/function_call_graph.h"
#include "analysis/import_call_plan.h"
#include "analysis/module_interface.h"
#include "analysis/receiver_independence.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "codegen/c_module_v1.h"
#include "goat/unicode.h"
#include "graph/expression.h"
#include "graph/module_import.h"
#include "graph/variable.h"
#include "lib/memory/allocate.h"
#include "test_macro.h"

#include <stdio.h>

static const analysis_event_t *
at(const analysis_collector_t *collector, analysis_event_kind_t kind, size_t row) {
    analysis_event_query_t query = {.kind = kind, .row = row};
    return find_analysis_event(collector, NULL, &query);
}

static const analysis_event_t *signature_at(const analysis_collector_t *collector,
                                            analysis_event_kind_t kind,
                                            size_t row,
                                            lattice_type_t type) {
    analysis_event_query_t query = {.kind = kind, .row = row};
    for (const analysis_event_t *event = find_analysis_event(collector, NULL, &query); event;
         event = find_analysis_event(collector, event, &query)) {
        if (event->function_summary->parameter_count == 1
            && event->function_summary->parameter_types[0]->type == type)
            return event;
    }
    return NULL;
}

static bool imported_dependencies_in_report(void) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const m = \"lib@1\";\n"
                      U"const caller = func(x){ return m.id(x); };\n"
                      U"const dead = func(x){ if(false) return m.id(x); return x; };\n"
                      U"const changing = func(x){ return m.replaced(x); };\n"));
    ASSERT(root);
    const char json[] =
        "{\"name\":\"lib\",\"version\":\"1\",\"functions\":[{\"functionId\":7,"
        "\"analysis\":{\"summaries\":[{\"when\":{\"arguments\":[{\"type\":\"integer\"}]},"
        "\"result\":{\"type\":\"integer\"},\"effects\":{\"unknown\":false,\"may\":[]}}]}}],"
        "\"externals\":{\"id\":{\"functionId\":7,\"mutable\":false},"
        "\"replaced\":{\"functionId\":7,\"mutable\":true}},"
        "\"native\":[{\"goatAbiVersion\":2,\"specializations\":["
        "{\"specializationId\":12,\"functionId\":7,\"signature\":{"
        "\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\"],\"result\":\"integer\"},"
        "\"when\":{\"argumentTypes\":[\"integer\"]}}]}]}";
    yyjson_doc *document = yyjson_read(json, sizeof(json) - 1, YYJSON_READ_NUMBER_AS_RAW);
    ASSERT(document);
    const module_interface_t interface = {yyjson_doc_get_root(document), NULL, NULL};
    // Module compilation normally lowers 'import "lib@1"' before parsing the remaining tokens.
    node_t *binding = get_node_child(get_node_child(root, 0), 0);
    ASSERT(binding && binding->vtbl->type == NODE_CONSTANT_DECLARATOR);
    node_t *literal = get_node_child(binding, 0);
    node_t *import = create_module_import_node(arena, (string_view_t){U"lib@1", 5}, literal);
    set_module_import_interface(import, &interface);
    ASSERT(replace_child_node(binding, literal, import));
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    // Seed independent caller signatures without letting a prior unknown-effect call erase them.
    const lattice_element_t *integer_arg = make_integer_element();
    const lattice_element_t *real_arg = make_real_element();
    for (size_t i = 1; i < 4; ++i) {
        node_t *declaration = get_node_child(get_node_child(root, i), 0);
        node_t *function = get_node_child(declaration, 0);
        ASSERT(function && function->vtbl->type == NODE_FUNCTION_OBJECT);
        function_summary_set_t *set = get_function_summaries(function);
        register_function_specialization(set, &integer_arg, 1);
        if (i == 1)
            register_function_specialization(set, &real_arg, 1);
    }
    add_call_graph_events(collector, build_function_call_graph(root, arena, 12));
    const analysis_event_t *integer =
        signature_at(collector, ANALYSIS_CALL_EDGE, 2, LATTICE_INTEGER);
    const analysis_event_t *real = signature_at(collector, ANALYSIS_CALL_EDGE, 2, LATTICE_REAL);
    ASSERT(integer && integer->imported && real && real->imported);
    ASSERT(integer->imported->function_id == 7 && integer->imported->unique_binding);
    ASSERT(integer->imported->has_native_signature && integer->imported->specialization_id == 12);
    ASSERT(integer->imported->service_abi == 2 && !real->imported->has_native_signature);
    ASSERT(integer->imported->argument_count == 1
           && integer->imported->argument_types[0]->type == LATTICE_INTEGER);
    ASSERT(integer->imported->result_type->type == LATTICE_INTEGER
           && integer->imported->effects == FUNCTION_EFFECT_NONE);
    ASSERT(real->imported->argument_types[0]->type == LATTICE_REAL
           && real->imported->result_type->type == LATTICE_TOP
           && real->imported->effects == FUNCTION_EFFECT_UNKNOWN);
    ASSERT(!at(collector, ANALYSIS_CALL_EDGE, 3));
    const analysis_event_t *changed = at(collector, ANALYSIS_CALL_EDGE, 4);
    ASSERT(changed && !changed->imported);
    string_value_t report = analysis_collector_to_text(collector);
    ASSERT(STRSTR(report.data, U"import lib@1#7("));
    ASSERT(
        STRSTR(report.data, U"services=unresolved native-signature=#12 mandatory-service-abi=2"));
    ASSERT(STRSTR(report.data, U"services=unresolved native-signature=unproven"));
    FREE_STRING(report);
    destroy_options(options);
    yyjson_doc_free(document);
    destroy_arena(arena);
    return true;
}

static bool literal_forwarder_emits_abi_table(void) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const forward = func(x,y){return (\"lib@1\").f(y,x);};"));
    ASSERT(root);
    node_t *declaration = get_node_child(get_node_child(root, 0), 0);
    node_t *function = get_node_child(declaration, 0);
    node_t *body = get_node_child(function, 1);
    node_t *site = get_node_child(get_node_child(body, 0), 0);
    node_t *member = get_node_child(site, 0), *receiver = get_node_child(member, 0);
    node_t *parent = receiver->vtbl->type == NODE_EXPRESSION_PARENTHESIZED ? receiver : member;
    node_t *literal = get_node_child(parent, 0);
    const char json[] =
        "{\"name\":\"lib\",\"version\":\"1\",\"functions\":[{\"functionId\":7,"
        "\"analysis\":{\"summaries\":[{\"when\":{\"arguments\":[{\"type\":\"integer\"},{\"type\":"
        "\"integer\"}]},"
        "\"result\":{\"type\":\"integer\"},\"effects\":{\"unknown\":false,\"may\":[]}}]}}],"
        "\"externals\":{\"f\":{\"functionId\":7,\"mutable\":false}},"
        "\"native\":[{\"goatAbiVersion\":2,\"specializations\":["
        "{\"specializationId\":12,\"functionId\":7,\"signature\":{"
        "\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\",\"integer\"],\"result\":\"integer\"}"
        ","
        "\"when\":{\"argumentTypes\":[\"integer\",\"integer\"]}}]}]}";
    yyjson_doc *document = yyjson_read(json, sizeof(json) - 1, YYJSON_READ_NUMBER_AS_RAW);
    ASSERT(document);
    const module_interface_t interface = {yyjson_doc_get_root(document), NULL, NULL};
    node_t *import = create_module_import_node(arena, (string_view_t){U"lib@1", 5}, literal);
    set_module_import_interface(import, &interface);
    ASSERT(replace_child_node(parent, literal, import));
    options_t *options = create_options();
    ASSERT(!analyze(root, &memory, options, NULL));
    function->bytecode_function_id = 1;
    const lattice_element_t *types[] = {make_integer_element(), make_integer_element()};
    register_function_specialization(get_function_summaries(function), types, 2);
    const node_t *roots[] = {root};
    c_module_v1_output_t result = generate_c_module_v1(arena, roots, 1);
    ASSERT(result.generated_count == 1 && result.import_requirements);
    ASSERT(STRSTR(result.source.data, U"goat_module_imports(context)"));
    ASSERT(STRSTR(result.source.data, U"services.imports = links->slots[0];"));
    const gchar_t *first = STRSTR(result.source.data, U"arguments[1],");
    const gchar_t *second = STRSTR(result.source.data, U"arguments[0],");
    ASSERT(first && second && first < second);
    ASSERT(STRSTR(result.source.data, U"services.imports->adapter(&callee"));
    ASSERT(STRSTR(result.source.data, U"status == GOAT_MODULE_PURE_RETRY"));
    destroy_c_module_v1_output(&result);
    destroy_options(options);
    yyjson_doc_free(document);
    destroy_arena(arena);
    return true;
}

bool test_call_graph_discovery() {
    ASSERT(imported_dependencies_in_report());
    ASSERT(literal_forwarder_emits_abi_table());
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const leaf=func(n){return n;};\n"
                      U"const caller=func(n){if(n==1)return 0;return leaf(n-1);};\n"
                      U"var result=caller(1); caller(1.5);\n"
                      U"const unused=func(n){return leaf(n);};"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    const analysis_event_t *leaf = signature_at(collector, ANALYSIS_CALL_GROUP, 1, LATTICE_INTEGER);
    const analysis_event_t *caller = at(collector, ANALYSIS_CALL_GROUP, 2);
    const analysis_event_t *edge = at(collector, ANALYSIS_CALL_EDGE, 2);
    ASSERT(leaf && caller && edge);
    ASSERT(!leaf->recursive && !caller->recursive && leaf->complete && caller->complete);
    ASSERT(leaf->component != caller->component && leaf->component_size == 1);
    ASSERT(edge->caller_id == caller->caller_id && edge->callee_id == leaf->caller_id);
    ASSERT(edge->callee_summary->function == leaf->node);
    ASSERT(edge->callee_summary->parameter_types[0]->type == LATTICE_INTEGER);
    const analysis_event_t *real = signature_at(collector, ANALYSIS_CALL_EDGE, 2, LATTICE_REAL);
    ASSERT(real && real->callee_summary->parameter_types[0]->type == LATTICE_REAL);
    ASSERT(real->callee_id != edge->callee_id && real->caller_id != edge->caller_id);
    ASSERT(!at(collector, ANALYSIS_CALL_GROUP, 4));
    ASSERT(signature_at(collector, ANALYSIS_FUNCTION_SUMMARY, 1, LATTICE_INTEGER)
               ->function_summary->return_type->type
           == LATTICE_INTEGER);
    ASSERT(caller->function_summary->status == FUNCTION_ANALYZED);
    ASSERT(at(collector, ANALYSIS_VALUE_WRITE, 3)->value->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(
        ((const integer_constant_element_t *)at(collector, ANALYSIS_VALUE_WRITE, 3)->value)->value
        == 0);
    string_value_t text = analysis_collector_to_text(collector);
    ASSERT(STRSTR(text.data, U": call-edge f") && STRSTR(text.data, U": call-group f"));
    FREE_STRING(text);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

static string_value_t recursive_source() {
    return STATIC_STRING(U"const even=func(n){if(n<1)return true;return odd(n-1);};\n"
                         U"const odd=func(n){if(n<1)return false;return even(n-1);};\n"
                         U"even(2);\n"
                         U"const self=func(n){if(n)return 1;return self(n);}; self(true);");
}

bool test_call_graph_recursion() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(&memory, recursive_source());
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    const analysis_event_t *even = at(collector, ANALYSIS_CALL_GROUP, 1);
    const analysis_event_t *odd = at(collector, ANALYSIS_CALL_GROUP, 2);
    const analysis_event_t *self = at(collector, ANALYSIS_CALL_GROUP, 4);
    ASSERT(even && odd && self);
    ASSERT(even->recursive && odd->recursive && even->component == odd->component);
    ASSERT(even->component_size == 2 && odd->component_size == 2);
    ASSERT(even->complete && odd->complete);
    ASSERT(self->recursive && self->component_size == 1 && self->component != even->component);
    const analysis_event_t *edge = at(collector, ANALYSIS_CALL_EDGE, 4);
    ASSERT(edge && edge->caller_id == edge->callee_id);
    ASSERT(self->function_summary->status == FUNCTION_ANALYZED);
    ASSERT(self->function_summary->return_type->type == LATTICE_INTEGER);
    const analysis_event_t *mutual = at(collector, ANALYSIS_CALL_EDGE, 1);
    ASSERT(mutual && mutual->callee_summary);
    string_value_t before = analysis_collector_to_text(collector);
    get_function_summaries(odd->node)->head->parameter_types[0] = make_real_element();
    ASSERT(mutual->callee_summary->parameter_types[0]->type == LATTICE_INTEGER);
    ASSERT(!analyze(root, &memory, options, NULL));
    string_value_t after = analysis_collector_to_text(collector);
    ASSERT(!STRCMP(before.data, after.data));
    FREE_STRING(before);
    FREE_STRING(after);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_call_graph_bindings() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const target=func(n){return n;};\n"
                      U"const alias=(target);\n"
                      U"const use=func(n){const print=alias;return print(n);}; use(1);\n"
                      U"var changing=target;\n"
                      U"const unknown=func(n){return changing(n);}; unknown(1);\n"
                      U"const shadow=func(target){return target(1);}; shadow(alias);\n"
                      U"const local=func(n){var t=func(x){return x;};t=func(x){return x+1;};return "
                      U"t(n);}; local(1);\n"
                      U"const dead=func(n){return n;target(n);}; dead(1);\n"
                      U"const native=func(){print(1);}; native();\n"
                      U"const guarded=func(n){if(later)return 0;return target(n);}; guarded(1);\n"
                      U"const later=func(){return 1;};\n"
                      U"const choose=func(flag){var f=flag?func(){return 5;}:func(){return 6;};\n"
                      U"return f();}; choose(true);"));
    ASSERT(root);
    options_t *options = create_options();
    analysis_collector_t *collector = create_analysis_collector(arena);
    ASSERT(!analyze(root, &memory, options, collector));
    const analysis_event_t *target = at(collector, ANALYSIS_CALL_GROUP, 1);
    const analysis_event_t *alias = at(collector, ANALYSIS_CALL_EDGE, 3);
    ASSERT(target && alias && alias->callee_summary->function == target->node);
    const analysis_event_t *unknown = at(collector, ANALYSIS_CALL_EDGE, 5);
    const analysis_event_t *shadow = at(collector, ANALYSIS_CALL_EDGE, 6);
    ASSERT(unknown && !unknown->callee_summary && !unknown->limited);
    ASSERT(shadow && !shadow->callee_summary);
    ASSERT(!at(collector, ANALYSIS_CALL_GROUP, 5)->complete);
    ASSERT(!at(collector, ANALYSIS_CALL_GROUP, 6)->complete);
    const analysis_event_t *local = at(collector, ANALYSIS_CALL_EDGE, 7);
    ASSERT(local && local->callee_summary);
    ASSERT(local->callee_summary->function->position->begin->column == 48);
    ASSERT(!at(collector, ANALYSIS_CALL_EDGE, 8));
    ASSERT(at(collector, ANALYSIS_CALL_GROUP, 8)->complete);
    ASSERT(!at(collector, ANALYSIS_CALL_EDGE, 9)->callee_summary);
    ASSERT(!at(collector, ANALYSIS_CALL_GROUP, 9)->complete);
    /* A constant function identity is not proof that its declaration has already run. */
    ASSERT(at(collector, ANALYSIS_CALL_EDGE, 10)->callee_summary->function == target->node);
    analysis_event_query_t query = {.kind = ANALYSIS_CALL_EDGE, .row = 13};
    const analysis_event_t *first = at(collector, ANALYSIS_CALL_EDGE, 13);
    ASSERT(first && first->callee_summary);
    const analysis_event_t *second = find_analysis_event(collector, first, &query);
    ASSERT(second && second->callee_summary);
    ASSERT(first->callee_summary->function != second->callee_summary->function);
    ASSERT(!find_analysis_event(collector, second, &query));
    string_value_t text = analysis_collector_to_text(collector);
    ASSERT(STRSTR(text.data, U"-> unknown") && STRSTR(text.data, U"partial"));
    FREE_STRING(text);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_call_graph_limits() {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(&memory, recursive_source());
    ASSERT(root);
    options_t *options = create_options();
    ASSERT(!analyze(root, &memory, options, NULL));
    function_call_graph_t *graph = build_function_call_graph(root, arena, 1);
    ASSERT(graph->count == 1 && graph->truncated);
    ASSERT(graph->head->edges && graph->head->edges->kind == CALL_TARGET_LIMIT);
    analysis_collector_t *collector = create_analysis_collector(arena);
    add_call_graph_events(collector, graph);
    const analysis_event_t *group = at(collector, ANALYSIS_CALL_GROUP, 1);
    const analysis_event_t *edge = at(collector, ANALYSIS_CALL_EDGE, 1);
    ASSERT(group && !group->complete && edge && edge->limited && !edge->callee_summary);
    string_value_t before = analysis_collector_to_text(collector);
    graph->head->component = 999;
    graph->head->summary->parameter_types[0] = make_real_element();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    string_value_t after = analysis_collector_to_text(collector);
    ASSERT(!STRCMP(before.data, after.data));
    ASSERT(group->function_summary->parameter_types[0]->type == LATTICE_INTEGER);
    ASSERT(group->component != 999);
    add_call_graph_events(NULL, graph);
    FREE_STRING(before);
    FREE_STRING(after);
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

bool test_receiver_independence(void) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const arithmetic=func(x){return x+1;};"
                      U"const projected=func(x){return (x);};"
                      U"const sensitive=func(x){return this.value+x;};"
                      U"const changed=func(x){x=x+1;return x;};"
                      U"const branch=func(x){return x>0?x:1;};"
                      U"const shadowed=func(x){{const x=2;return x;}};"
                      U"const outside=4; const captured=func(x){return outside+x;};"
                      U"const called=func(x){return arithmetic(x);};"));
    ASSERT(root);
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    const lattice_element_t *integer[] = {make_integer_element()};
    const lattice_element_t *real[] = {make_real_element()};
    const lattice_element_t *unknown[] = {make_top_element()};
    node_t *fn = get_node_child(get_node_child(get_node_child(root, 0), 0), 0);
    ASSERT(source_receiver_independent(fn, integer, 1));
    ASSERT(!source_receiver_independent(fn, real, 1));
    ASSERT(!source_receiver_independent(fn, unknown, 1));
    ASSERT(!source_receiver_independent(fn, integer, 0));

    node_t *projection = get_node_child(get_node_child(get_node_child(root, 1), 0), 0);
    ASSERT(source_receiver_independent(projection, real, 1));
    node_t *read = get_node_child(get_node_child(get_node_child(projection, 1), 0), 0);
    if (read->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        read = get_node_child(read, 0);
    ASSERT(read->vtbl->type == NODE_VARIABLE);
    /* Even an exact same-pointer lexical candidate is insufficient for a
       read the resolver has marked dynamic. */
    ((variable_t *)read)->dynamic_lookup = true;
    ASSERT(!source_receiver_independent(projection, real, 1));

    for (size_t i = 2; i < 9; ++i) {
        if (i == 6)
            continue; /* outside itself is a value, not a function. */
        fn = get_node_child(get_node_child(get_node_child(root, i), 0), 0);
        ASSERT(fn && fn->vtbl->type == NODE_FUNCTION_OBJECT);
        ASSERT(!source_receiver_independent(fn, integer, 1));
    }
    destroy_options(options);
    destroy_arena(arena);
    return true;
}

static bool attach_planned_imports(node_t *n, arena_t *arena, const module_interface_t *interface) {
    for (size_t i = 0; i < get_node_child_count(n); ++i) {
        node_t *child = get_node_child(n, i);
        if (child->vtbl->type == NODE_STATIC_STRING) {
            node_t *import = create_module_import_node(arena, (string_view_t){U"lib@1", 5}, child);
            set_module_import_interface(import, interface);
            if (!replace_child_node(n, child, import))
                return false;
        } else if (!attach_planned_imports(child, arena, interface))
            return false;
    }
    return true;
}

bool test_import_call_plan(void) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root = parse_analysis_test_program(
        &memory,
        STATIC_STRING(U"const branch=func(x,y,b){"
                      U"if(b)return (\"lib@1\").f(y,x); return (\"lib@1\").f(x,y);};"
                      U"const effects=func(x,y,b){"
                      U"(\"lib@1\").f(x,y); return (\"lib@1\").f(x,y);};"
                      U"const partial=func(x,y,b){"
                      U"if(b)return (\"lib@1\").f(x,y); return (\"lib@1\").missing(x,y);};"
                      U"const holder=\"lib@1\";"
                      U"const captured=func(x,y,b){return holder.f(x,y);};"
                      U"const recursive=func(x,y,b){return recursive(x,y,b);};"
                      U"const wrapper=func(x,y,b){effects(y,x,b); return branch(y,x,b);};"
                      U"const nested=func(x,y,b){return wrapper(y,x,b);};"
                      U"const mutual_a=func(x,y,b){return mutual_b(x,y,b);};"
                      U"const mutual_b=func(x,y,b){"
                      U"if(b)return mutual_a(x,y,b); return branch(x,y,b);};"
                      U"var changing=branch;"
                      U"const mutable=func(x,y,b){return changing(x,y,b);};"
                      U"const shadowed=func(branch,y,b){return branch(y,y,b);};"
                      U"const partial_wrapper=func(x,y,b){return partial(x,y,b);};"
                      U"const wrong_arity=func(x,y,b){return branch(x,y);};"
                      U"const over_budget=func(x,y,b){"
                      U"effects(x,y,b); effects(x,y,b); effects(x,y,b); effects(x,y,b);"
                      U"effects(x,y,b); effects(x,y,b); effects(x,y,b); effects(x,y,b);"
                      U"return branch(x,y,b);};"));
    ASSERT(root);
    const char json[] =
        "{\"name\":\"lib\",\"version\":\"1\",\"functions\":[{\"functionId\":7,"
        "\"analysis\":{\"summaries\":[{\"when\":{\"arguments\":[{\"type\":\"integer\"},{\"type\":"
        "\"integer\"}]},"
        "\"result\":{\"type\":\"integer\"},\"effects\":{\"unknown\":false,\"may\":[]}}]}}],"
        "\"externals\":{\"f\":{\"functionId\":7,\"mutable\":false}},"
        "\"native\":[{\"goatAbiVersion\":2,\"specializations\":["
        "{\"specializationId\":12,\"functionId\":7,\"signature\":{"
        "\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\",\"integer\"],\"result\":\"integer\"}"
        ","
        "\"when\":{\"argumentTypes\":[\"integer\",\"integer\"]}}]}]}";
    yyjson_doc *document = yyjson_read(json, sizeof(json) - 1, YYJSON_READ_NUMBER_AS_RAW);
    ASSERT(document);
    const module_interface_t interface = {yyjson_doc_get_root(document), NULL, NULL};
    ASSERT(attach_planned_imports(root, arena, &interface));
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    ASSERT(!analyze(root, &memory, options, NULL));
    const lattice_element_t *types[] = {make_integer_element(),
                                        make_integer_element(),
                                        make_boolean_element()};
    function_summary_t signature = {.return_type = make_integer_element(),
                                    .parameter_count = 3,
                                    .parameter_types = types};
    for (size_t i = 0; i < 2; ++i) {
        signature.function = get_node_child(get_node_child(get_node_child(root, i), 0), 0);
        const import_call_plan_t *plan = plan_direct_import_calls(arena, &signature);
        const import_call_plan_t *again = plan_direct_import_calls(arena, &signature);
        ASSERT(plan && again && plan->count == 2 && again->count == 2);
        ASSERT(plan->sites[0].site != plan->sites[1].site);
        for (size_t j = 0; j < plan->count; ++j) {
            const import_call_site_t *site = plan->sites + j;
            ASSERT(site->site == again->sites[j].site && site->target->function_id == 7
                   && site->specialization == 12 && site->count == 2);
            ASSERT(site->indexes[0] == (!i && !j ? 1 : 0));
            ASSERT(site->indexes[1] == (!i && !j ? 0 : 1));
        }
    }
    for (size_t i = 2; i < 6; ++i) {
        if (i == 3)
            continue; /* Module value, not a function. */
        signature.function = get_node_child(get_node_child(get_node_child(root, i), 0), 0);
        ASSERT(!plan_direct_import_calls(arena, &signature)); /* Partial, captured or recursive. */
    }
    signature.function = get_node_child(get_node_child(get_node_child(root, 7), 0), 0);
    const import_call_plan_t *graph = plan_import_helper_graph(arena, &signature);
    const import_call_plan_t *repeat = plan_import_helper_graph(arena, &signature);
    ASSERT(graph && repeat && graph->helper_count == 3 && graph->count == 4);
    ASSERT(!plan_direct_import_calls(arena, &signature)); /* Analysis is not admission. */
    for (size_t i = 0; i < graph->helper_count; ++i) {
        const import_helper_call_t *edge = graph->helpers + i;
        ASSERT(edge->site == repeat->helpers[i].site
               && edge->declaration == edge->function->parent);
        ASSERT(edge->parent == (i ? 0 : SIZE_MAX));
        ASSERT(edge->first_import == (i == 2 ? 2 : 0));
        ASSERT(edge->import_count == (i ? 2 : 4));
        ASSERT(edge->indexes[0] == (i ? 0 : 1) && edge->indexes[1] == (i ? 1 : 0));
    }
    for (size_t i = 0; i < graph->count; ++i) {
        ASSERT(graph->sites[i].site == repeat->sites[i].site);
        ASSERT(graph->sites[i].indexes[0] == (i == 2 ? 1 : 0));
        ASSERT(graph->sites[i].indexes[1] == (i == 2 ? 0 : 1));
    }
    ASSERT(receiver_scalar_kind(graph->result) == LATTICE_INTEGER);
    types[2] = make_integer_element();
    ASSERT(!plan_import_helper_graph(arena, &signature)); /* Nested branch needs a bool. */
    types[2] = make_boolean_element();
    for (size_t i = 8; i < 16; ++i) {
        if (i == 10)
            continue; /* Not a function declaration. */
        signature.function = get_node_child(get_node_child(get_node_child(root, i), 0), 0);
        ASSERT(!plan_import_helper_graph(arena, &signature));
    }
    signature.function = get_node_child(get_node_child(get_node_child(root, 0), 0), 0);
    ((node_t *)signature.function)->bytecode_function_id = 1;
    register_function_specialization(get_function_summaries(signature.function), types, 3);
    const node_t *roots[] = {root};
    c_module_v1_output_t c = generate_c_module_v1(arena, roots, 1);
    ASSERT(c.generated_count == 1 && c.import_requirements);
    ASSERT(STRSTR(c.source.data, U"if (arguments[2].payload)"));
    ASSERT(STRSTR(c.source.data, U"services.imports = links->slots[0];"));
    ASSERT(STRSTR(c.source.data, U"services.imports = links->slots[1];"));
    ASSERT(STRSTR(c.source.data, U"return GOAT_MODULE_RESOURCE_LIMIT;"));
    destroy_c_module_v1_output(&c);
    types[0] = make_real_element();
    ASSERT(!plan_direct_import_calls(arena, &signature)); /* No compatible native contract. */
    destroy_options(options);
    yyjson_doc_free(document);
    destroy_arena(arena);
    return true;
}
