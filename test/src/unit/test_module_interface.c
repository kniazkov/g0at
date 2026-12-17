/** @file test_module_interface.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact values, conservative summary selection and metadata-only references.
 */
#include "test_module_interface.h"

#include "analysis/abstract_state.h"
#include "analysis/function_call.h"
#include "analysis/function_summary.h"
#include "analysis/module_interface.h"
#include "cli/options.h"
#include "common/module_compilation.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "graph/scope.h"
#include "test_macro.h"

#include <stdio.h>
#include <string.h>

static yyjson_doc *raw(const char *json) {
    return yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
}

bool test_module_interface_values() {
    arena_t *arena = create_arena(8);
    const char *texts[] = {"{\"type\":\"integer\",\"value\":9007199254740993}",
                           "{\"type\":\"integer\",\"value\":-9223372036854775808}",
                           "{\"type\":\"integer\",\"value\":9223372036854775807}",
                           "{\"type\":\"integer\",\"range\":{\"min\":-2,\"max\":7}}",
                           "{\"type\":\"string\",\"value\":\"a\\u0000b\"}",
                           "{\"type\":\"character\",\"value\":\"\\ud83d\\ude00\"}",
                           "{\"type\":\"real\",\"value\":\"8000000000000000\"}",
                           "{\"type\":\"real\",\"value\":\"7ff0000000000001\"}",
                           "{\"type\":\"array\",\"empty\":true}",
                           "{\"nonNull\":true}",
                           "{}",
                           "{\"type\":\"boolean\",\"value\":false}"};
    const lattice_element_t *values[12];
    for (size_t i = 0; i < 12; i++) {
        yyjson_doc *doc = raw(texts[i]);
        ASSERT(doc);
        values[i] = module_interface_facts(yyjson_doc_get_root(doc), arena);
        yyjson_doc_free(doc);
    }
    ASSERT(((const integer_constant_element_t *)values[0])->value == INT64_C(9007199254740993));
    ASSERT(((const integer_constant_element_t *)values[1])->value == INT64_MIN);
    ASSERT(((const integer_constant_element_t *)values[2])->value == INT64_MAX);
    ASSERT(values[3]->type == LATTICE_INTEGER_RANGE);
    ASSERT(((const integer_range_element_t *)values[3])->min == -2);
    ASSERT(((const integer_range_element_t *)values[3])->max == 7);
    string_view_t string = ((const string_constant_element_t *)values[4])->value;
    ASSERT(string.length == 3 && string.data[0] == U'a' && !string.data[1]
           && string.data[2] == U'b');
    ASSERT(((const char_constant_element_t *)values[5])->value == 0x1f600);
    uint64_t bits;
    memcpy(&bits, &((const real_constant_element_t *)values[6])->value, sizeof(bits));
    ASSERT(bits == UINT64_C(0x8000000000000000));
    ASSERT(values[7]->type == LATTICE_REAL); /* NaN payload cannot survive lattice joins. */
    ASSERT(values[8]->type == LATTICE_TYPED_ARRAY);
    ASSERT(((const typed_array_element_t *)values[8])->element_type == LATTICE_BOTTOM);
    ASSERT(values[9]->type == LATTICE_NOT_NULL && values[10]->type == LATTICE_TOP);
    ASSERT(values[11]->type == LATTICE_FALSE);
    destroy_arena(arena);
    return true;
}

/** Const bindings and pure results do not establish deep independence. */
static bool test_contract_invalidation(void) {
    const char *contracts[] = {
        "{\"when\":{},\"result\":{\"type\":\"array\"},"
        "\"effects\":{\"may\":[],\"unknown\":false}}",
        "{\"when\":{},\"effects\":{\"may\":[\"externalRead\"],\"unknown\":false}}",
        "{\"when\":{},\"effects\":{\"may\":[\"output\"],\"unknown\":true}}",
        "{\"when\":{},\"effects\":{\"may\":[\"externalWrite\"],\"unknown\":false}}",
        "{\"when\":{},\"result\":{\"type\":\"array\"}}"};
    const uint32_t expected_effects[] = {FUNCTION_EFFECT_NONE,
                                         FUNCTION_EFFECT_EXTERNAL_READ,
                                         FUNCTION_EFFECT_UNKNOWN,
                                         FUNCTION_EFFECT_EXTERNAL_WRITE,
                                         FUNCTION_EFFECT_UNKNOWN};
    node_vtbl_t constant = {.type = NODE_CONSTANT_DECLARATOR};
    for (size_t i = 0; i < sizeof(contracts) / sizeof(*contracts); i++) {
        arena_t *arena = create_arena(8);
        char json[512];
        snprintf(json, sizeof(json), "{\"analysis\":{\"summaries\":[%s]}}", contracts[i]);
        yyjson_doc *doc = raw(json);
        ASSERT(doc);
        imported_function_t function = {"owner", "1", 1, yyjson_doc_get_root(doc), NULL};
        abstract_state_t *state = create_abstract_state(arena);
        state->module_constants = true;
        declarator_t items = {.base = {.vtbl = &constant}};
        declarator_t result_alias = {.base = {.vtbl = &constant}};
        declarator_t maybe_items = {.base = {.vtbl = &constant}};
        declarator_t scalar = {.base = {.vtbl = &constant}};
        declarator_t variable = {0};
        const lattice_element_t *array = make_typed_array_element(arena, LATTICE_INTEGER);
        const lattice_element_t *number = make_integer_constant_element(arena, 42);
        const lattice_element_t *maybe_array = make_nullable_element(arena, array);
        set_in_abstract_state(state, &maybe_items, maybe_array);
        set_in_abstract_state(state, &items, array);
        set_in_abstract_state(state, &result_alias, array);
        set_in_abstract_state(state, &scalar, number);
        set_in_abstract_state(state, &variable, number);
        uint32_t effects;
        interpret_imported_call(&function, NULL, 0, state, &effects);
        ASSERT(effects == expected_effects[i]);
        bool invalidates = i >= 2;
        ASSERT(get_from_abstract_state(state, &items)->type
               == (invalidates ? LATTICE_ARRAY : LATTICE_TYPED_ARRAY));
        ASSERT(get_from_abstract_state(state, &result_alias)->type
               == (invalidates ? LATTICE_ARRAY : LATTICE_TYPED_ARRAY));
        ASSERT(get_from_abstract_state(state, &variable)->type
               == (invalidates ? LATTICE_TOP : LATTICE_INTEGER_CONSTANT));
        ASSERT(get_from_abstract_state(state, &maybe_items)
               == (invalidates ? make_top_element() : maybe_array));
        state->concurrent_bindings = true;
        ASSERT(get_from_abstract_state(state, &maybe_items) == make_top_element());
        ASSERT(get_from_abstract_state(state, &scalar) == number);
        ASSERT(state->control_flow == FLOW_NORMAL);
        destroy_abstract_state(state);
        yyjson_doc_free(doc);
        destroy_arena(arena);
    }
    return true;
}

/** Scalar observations cannot select a custom-dispatch contract. */
static bool test_operator_contract_selection(void) {
    arena_t *arena = create_arena(8);
    yyjson_doc *doc =
        raw("{\"analysis\":{\"summaries\":["
            "{\"when\":{\"arguments\":[{\"type\":\"integer\"}]},"
            "\"result\":{\"type\":\"integer\"},\"effects\":{\"may\":[],\"unknown\":false}},"
            "{\"when\":{\"arguments\":[{\"type\":\"object\"}]},"
            "\"effects\":{\"may\":[],\"unknown\":true}}]}}");
    ASSERT(doc);
    imported_function_t function = {"owner", "1", 1, yyjson_doc_get_root(doc), NULL};
    abstract_state_t *state = create_abstract_state(arena);
    declarator_t captured = {0};
    const lattice_element_t *domains[] = {make_integer_element(),
                                          make_user_defined_object_element(),
                                          make_top_element(),
                                          make_not_null_element()};
    for (size_t i = 0; i < sizeof(domains) / sizeof(*domains); ++i) {
        set_in_abstract_state(state, &captured, make_integer_constant_element(arena, 7));
        uint32_t effects;
        const lattice_element_t *result =
            interpret_imported_call(&function, &domains[i], 1, state, &effects);
        ASSERT(result->type == (i ? LATTICE_TOP : LATTICE_INTEGER));
        ASSERT(effects == (i ? FUNCTION_EFFECT_UNKNOWN : FUNCTION_EFFECT_NONE));
        ASSERT(get_from_abstract_state(state, &captured)->type
               == (i ? LATTICE_TOP : LATTICE_INTEGER_CONSTANT));
        ASSERT(state->control_flow == FLOW_NORMAL);
    }
    destroy_abstract_state(state);
    yyjson_doc_free(doc);
    destroy_arena(arena);
    return true;
}

static bool test_nullable_contracts(void) {
    arena_t *arena = create_arena(8);
    const lattice_element_t *seven = make_integer_constant_element(arena, 7);
    const lattice_element_t *items = make_typed_array_element(arena, LATTICE_INTEGER);

    const struct {
        const char *guard;
        const lattice_element_t *payload;
    } cases[] = {{"{\"nonNull\":true}", seven},
                 {"{\"type\":\"integer\"}", seven},
                 {"{\"type\":\"integer\",\"value\":7}", seven},
                 {"{\"type\":\"array\",\"elements\":{\"type\":\"integer\"}}", items}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        char json[256];
        snprintf(json,
                 sizeof(json),
                 "{\"analysis\":{\"summaries\":[{\"when\":{\"arguments\":[%s]},"
                 "\"normalReturn\":false,\"effects\":{\"may\":[],\"unknown\":false}}]}}",
                 cases[i].guard);
        yyjson_doc *doc = raw(json);
        ASSERT(doc);
        imported_function_t function = {"owner", "1", 1, yyjson_doc_get_root(doc), NULL};
        abstract_state_t *state = create_abstract_state(arena);
        const lattice_element_t *arg = make_nullable_element(arena, cases[i].payload);
        uint32_t effects;
        ASSERT(interpret_imported_call(&function, &arg, 1, state, &effects) == make_top_element());
        ASSERT(effects == FUNCTION_EFFECT_UNKNOWN && state->control_flow == FLOW_NORMAL);
        ASSERT(interpret_imported_call(&function, &cases[i].payload, 1, state, &effects)
               == make_bottom_element());
        ASSERT(effects == FUNCTION_EFFECT_NONE && state->control_flow == FLOW_UNREACHABLE);
        destroy_abstract_state(state);
        yyjson_doc_free(doc);
    }
    destroy_arena(arena);
    return true;
}

bool test_module_interface_calls() {
    ASSERT(test_nullable_contracts());
    ASSERT(test_operator_contract_selection());
    ASSERT(test_contract_invalidation());
    arena_t *arena = create_arena(8);
    yyjson_doc *doc =
        raw("{\"analysis\":{\"summaries\":["
            "{\"when\":{\"arguments\":[{\"type\":\"integer\",\"range\":{\"min\":1,\"max\":8}}]},"
            "\"result\":{\"type\":\"integer\",\"range\":{\"min\":2,\"max\":10}},\"effects\":{"
            "\"may\":[],\"unknown\":false}},"
            "{\"when\":{\"arguments\":[{\"type\":\"integer\",\"value\":3}]},"
            "\"result\":{\"type\":\"integer\",\"value\":6}},"
            "{\"when\":{\"arguments\":[{\"type\":\"null\"}]},\"normalReturn\":false},"
            "{\"when\":{\"arguments\":[{\"type\":\"real\",\"value\":\"7ff0000000000001\"}]},"
            "\"result\":{\"type\":\"boolean\",\"value\":true}}]}}");
    ASSERT(doc);
    imported_function_t function = {"owner", "1", 1, yyjson_doc_get_root(doc), NULL};
    abstract_state_t *state = create_abstract_state(arena);
    const lattice_element_t *args[] = {make_integer_constant_element(arena, 3), make_top_element()};
    uint32_t effects;
    const lattice_element_t *result = interpret_imported_call(&function, args, 2, state, &effects);
    ASSERT(result->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)result)->value == 6 && !effects);
    args[0] = lattice_join(arena, make_integer_constant_element(arena, 1), args[0]);
    result = interpret_imported_call(&function, args, 1, state, &effects);
    ASSERT(result->type == LATTICE_INTEGER_RANGE && !effects);
    args[0] = make_integer_range_element(arena, 1, 8);
    result = interpret_imported_call(&function, args, 1, state, &effects);
    ASSERT(result->type == LATTICE_INTEGER_RANGE && !effects);
    args[0] = make_integer_range_element(arena, 0, 8);
    result = interpret_imported_call(&function, args, 1, state, &effects);
    ASSERT(result->type == LATTICE_TOP && effects == FUNCTION_EFFECT_UNKNOWN);
    args[0] = make_top_element();
    ASSERT(interpret_imported_call(&function, args, 1, state, NULL)->type == LATTICE_TOP);
    args[0] = make_real_element();
    ASSERT(interpret_imported_call(&function, args, 1, state, NULL)->type == LATTICE_TOP);
    ASSERT(interpret_imported_call(&function, args, 0, state, NULL)->type == LATTICE_BOTTOM);
    ASSERT(state->control_flow == FLOW_UNREACHABLE);
    destroy_abstract_state(state);
    yyjson_doc_free(doc);
    destroy_arena(arena);
    return true;
}

typedef struct {
    yyjson_val *owner;
    size_t calls;
} resolver_t;

static yyjson_val *resolve(void *context, const char *name, const char *version) {
    resolver_t *resolver = context;
    resolver->calls++;
    return !strcmp(name, "owner") && !strcmp(version, "2") ? resolver->owner : NULL;
}

bool test_module_interface_references() {
    arena_t *arena = create_arena(8);
    yyjson_doc *owner = raw("{\"name\":\"owner\",\"version\":\"2\",\"functions\":["
                            "{\"functionId\":4294967295,\"parameters\":[]}]}");
    yyjson_doc *middle =
        raw("{\"name\":\"middle\",\"version\":\"1\",\"externals\":{"
            "\"f\":{\"mutable\":false,\"type\":\"function\",\"functionRef\":{"
            "\"module\":\"owner\",\"version\":\"2\",\"functionId\":4294967295}},"
            "\"changing\":{\"mutable\":true},\"unknown\":{\"mutable\":false},"
            "\"false\":{\"mutable\":false,\"type\":\"boolean\",\"value\":false}}}");
    ASSERT(owner && middle);
    resolver_t resolver = {yyjson_doc_get_root(owner), 0};
    module_interface_t interface = {yyjson_doc_get_root(middle), resolve, &resolver};
    const lattice_element_t *scope = make_module_scope_element(arena, &interface);
    const lattice_element_t *value =
        module_interface_member(scope, (string_view_t){U"f", 1}, arena);
    ASSERT(value->type == LATTICE_KNOWN_FUNCTION && resolver.calls == 1);
    const imported_function_t *function = ((const known_function_element_t *)value)->imported;
    ASSERT(function && function->function_id == UINT32_MAX && !strcmp(function->module, "owner"));
    ASSERT(!((const known_function_element_t *)value)->node);
    ASSERT(module_interface_member(scope, (string_view_t){U"changing", 8}, arena)->type
           == LATTICE_TOP);
    ASSERT(module_interface_member(scope, (string_view_t){U"unknown", 7}, arena)->type
           == LATTICE_TOP);
    ASSERT(module_interface_member(scope, (string_view_t){U"missing", 7}, arena)->type
           == LATTICE_TOP);
    ASSERT(module_interface_member(scope, (string_view_t){U"false", 5}, arena)->type
           == LATTICE_FALSE);
    module_interface_t other = {yyjson_doc_get_root(owner), NULL, NULL};
    const lattice_element_t *joined =
        lattice_join(arena, scope, make_module_scope_element(arena, &other));
    ASSERT(joined == make_user_defined_object_element());
    ASSERT(module_interface_member(joined, (string_view_t){U"f", 1}, arena)->type == LATTICE_TOP);
    yyjson_doc_free(owner);
    yyjson_doc_free(middle);
    destroy_arena(arena);
    return true;
}

/** Inject internal domains after source analysis, before serializing version-one metadata. */
static bool inject_nullable_facts(node_t *root,
                                  parser_memory_t *memory,
                                  analysis_collector_t *collector,
                                  void *context) {
    declarator_t *scalar = find_symbol_in_scope(root->scope, U"scalar");
    declarator_t *callable = find_symbol_in_scope(root->scope, U"callable");
    ASSERT(scalar && callable);
    node_t *function = get_node_child(&callable->base, 0);
    ASSERT(function && function->vtbl->type == NODE_FUNCTION_OBJECT);
    function_summary_set_t *set = get_function_summaries(function);
    const lattice_element_t *seven = make_integer_constant_element(set->arena, 7);
    scalar->abstract_value = make_nullable_element(set->arena, seven);
    reset_function_summary_set(set);
    const lattice_element_t *integer = make_integer_element();
    function_summary_t *valid = register_function_specialization(set, &integer, 1);
    valid->return_type = scalar->abstract_value;
    valid->effects = FUNCTION_EFFECT_OUTPUT;
    valid->status = FUNCTION_ANALYZED;
    const lattice_element_t *string = make_string_element();
    function_summary_t *conditional = register_function_specialization(set, &string, 1);
    conditional->parameter_types[0] = make_nullable_element(set->arena, string);
    conditional->return_type = make_bottom_element();
    conditional->status = FUNCTION_ANALYZED;
    return true;
}

bool test_nullable_module_exports(void) {
    char source[] = "external scalar = 7; external callable = func(x){ return x; };";
    module_source_t file = {.path = "example.goat",
                            .name = "example.goat",
                            .external = true,
                            .source = source,
                            .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &file, .count = 1};
    options_t options = {.optimization_level = OPTIMIZATION_ALL};
    module_compilation_t *compilation = NULL;
    module_compilation_error_t error = {0};
    ASSERT(compile_module_sources_configured(&sources,
                                             NULL,
                                             NULL,
                                             &options,
                                             inject_nullable_facts,
                                             NULL,
                                             NULL,
                                             NULL,
                                             &compilation,
                                             &error));
    yyjson_val *metadata = yyjson_doc_get_root(compilation->metadata);
    yyjson_val *scalar = yyjson_obj_get(yyjson_obj_get(metadata, "externals"), "scalar");
    ASSERT(yyjson_obj_size(scalar) == 1 && yyjson_is_false(yyjson_obj_get(scalar, "mutable")));
    yyjson_val *function = yyjson_arr_get_first(yyjson_obj_get(metadata, "functions"));
    yyjson_val *summaries = yyjson_obj_get(yyjson_obj_get(function, "analysis"), "summaries");
    ASSERT(yyjson_arr_size(summaries) == 1);
    yyjson_val *summary = yyjson_arr_get_first(summaries);
    yyjson_val *args = yyjson_obj_get(yyjson_obj_get(summary, "when"), "arguments");
    ASSERT(yyjson_equals_str(yyjson_obj_get(yyjson_arr_get_first(args), "type"), "integer"));
    ASSERT(!yyjson_obj_get(summary, "result"));
    ASSERT(!yyjson_obj_get(summary, "normalReturn"));
    free_module_compilation(compilation);
    clear_module_compilation_error(&error);
    return true;
}
