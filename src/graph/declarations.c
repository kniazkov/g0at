/**
 * @file declarations.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of variable and constant declaration nodes.
 */

#include "declarations.h"

#include "analysis/abstract_state.h"
#include "analysis/binding_identity.h"
#include "analysis/c_body.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "codegen/c_locals.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "expression.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"
#include "loop.h"
#include "replacement.h"
#include "statement.h"

#include <assert.h>

size_t get_property_count_of_declarator(const node_t *node) {
    const declarator_t *decl = (const declarator_t *)node;
    return (decl->abstract_value ? 1 : 0) + (decl->modifier != ACCESS_FILE);
}

void set_declaration_modifier(node_t *declaration, access_modifier_t modifier) {
    for (size_t i = 0; i < get_node_child_count(declaration); i++)
        ((declarator_t *)get_node_child(declaration, i))->modifier = modifier;
}

bool has_access_modifiers(const node_t *node) {
    if (node->vtbl->type == NODE_FOR_IN && get_for_in_declarator(node)->modifier != ACCESS_FILE)
        return true;
    if (is_declarator(node->vtbl->type) && ((const declarator_t *)node)->modifier != ACCESS_FILE)
        return true;
    for (size_t i = 0; i < get_node_child_count(node); i++)
        if (has_access_modifiers(get_node_child(node, i)))
            return true;
    return false;
}

static const gchar_t *declaration_keyword(const node_t *node, bool constant) {
    const declarator_t *decl = (const declarator_t *)replacement_original(get_node_child(node, 0));
    if (decl->lazy) {
        switch (decl->modifier) {
            case ACCESS_EXTERNAL:
                return U"external lazy const ";
            case ACCESS_PUBLIC:
                return U"public lazy const ";
            case ACCESS_PROTECTED:
                return U"protected lazy const ";
            case ACCESS_PRIVATE:
                return U"private lazy const ";
            default:
                return U"lazy const ";
        }
    }
    switch (decl->modifier) {
        case ACCESS_EXTERNAL:
            return constant ? U"external const " : U"external var ";
        case ACCESS_PUBLIC:
            return constant ? U"public const " : U"public var ";
        case ACCESS_PROTECTED:
            return constant ? U"protected const " : U"protected var ";
        case ACCESS_PRIVATE:
            return constant ? U"private const " : U"private var ";
        default:
            return constant ? U"const " : U"var ";
    }
}

/** @brief Implements node_vtbl_t::can_generate_c_code for a complete numeric body. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    if (!context || !context->graph)
        return false;
    if (!is_declarator(node->vtbl->type))
        return c_body_children(node, value, context);
    return !((const declarator_t *)node)->lazy && get_node_child_count(node) == 1
           && c_local_binding(context,
                              (const declarator_t *)node,
                              c_expression_type(context, get_node_child(node, 0)));
}

/** @brief Implements @ref node_vtbl_t::get_property. */
const gchar_t *
get_property_of_declarator(const node_t *node, size_t index, node_display_value_t *out_value) {
    const declarator_t *decl = (const declarator_t *)node;
    if (decl->modifier != ACCESS_FILE) {
        if (index == 0) {
            const gchar_t *text = decl->modifier == ACCESS_PUBLIC      ? U"public"
                                  : decl->modifier == ACCESS_EXTERNAL  ? U"external"
                                  : decl->modifier == ACCESS_PROTECTED ? U"protected"
                                                                       : U"private";
            *out_value = (node_display_value_t){.text = {text, STRLEN(text), false},
                                                .kind = NODE_DISPLAY_VALUE_PLAIN};
            return U"access";
        }
        index--;
    }
    if (index == 0 && decl->abstract_value) {
        *out_value =
            (node_display_value_t){.text = lattice_to_string(decl->abstract_value),
                                   .kind = decl->abstract_value->type == LATTICE_STRING_CONSTANT
                                               ? NODE_DISPLAY_VALUE_STRING_LITERAL
                                               : NODE_DISPLAY_VALUE_PLAIN};
        return U"abstract";
    } else {
        *out_value =
            (node_display_value_t){.text = EMPTY_STRING_VALUE, .kind = NODE_DISPLAY_VALUE_PLAIN};
        return NULL;
    }
}

/** @brief A single variable declarator in a declaration statement. */
typedef struct {
    /** @brief Base declarator structure. */
    declarator_t base;

    /**
     * @brief Optional initializer expression for the variable.
     *
     * If not NULL, this expression will be evaluated and its result will become the initial value
     * of the variable.
     */
    expression_t *initial;
} variable_declarator_t;

/** @brief Implements node_vtbl_t::replace_child for the expression slot. */
static bool vdeclr_replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    variable_declarator_t *owner = (variable_declarator_t *)node;
    if (!owner->initial || (node_t *)owner->initial != old_child
        || !is_expression(new_child->vtbl->type))
        return false;
    owner->initial = (expression_t *)new_child;
    return true;
}

/** @brief Implements @ref node_vtbl_t::get_data. */
static node_display_value_t vdeclr_get_data(const node_t *node) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    return (node_display_value_t){.text = VIEW_TO_VALUE(decl->base.name),
                                  .kind = NODE_DISPLAY_VALUE_PLAIN};
}

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t vdeclr_get_child_count(const node_t *node) {
    variable_declarator_t *decl = (variable_declarator_t *)node;
    return decl->initial == NULL ? 0 : 1;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *vdeclr_get_child(const node_t *node, size_t index) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    if (index == 0 && decl->initial) {
        return &decl->initial->base;
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::get_child_tag. */
static const gchar_t *vdeclr_get_child_tag(const node_t *node, size_t index) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    if (index == 0 && decl->initial) {
        return U"initial";
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t vdeclr_generate_goat_code(const node_t *node) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    if (decl->initial) {
        string_builder_t builder;
        string_value_t initial_as_string = generate_goat_code_from_expression(decl->initial);
        init_string_builder(&builder, decl->base.name.length + 3 + initial_as_string.length);
        append_string_view(&builder, decl->base.name);
        append_static_string(&builder, U" = ");
        string_value_t value = append_string_value(&builder, initial_as_string);
        FREE_STRING(initial_as_string);
        return value;
    } else {
        return VIEW_TO_VALUE(decl->base.name);
    }
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
vdeclr_generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    append_formatted_source(builder, VIEW_TO_VALUE(decl->base.name));
    if (decl->initial) {
        append_static_source(builder, U" = ");
        generate_indented_goat_code_from_expression(decl->initial, builder, indent);
    }
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t
vdeclr_generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const variable_declarator_t *decl = (const variable_declarator_t *)node;
    instr_index_t first;
    if (decl->initial) {
        first = generate_bytecode_from_expression(decl->initial, code, data);
    } else {
        first = add_instruction(code, (instruction_t){.opcode = NIL});
    }
    uint32_t index = add_string_to_data_segment_ex(data, decl->base.name);
    if (decl->base.modifier != ACCESS_FILE)
        add_instruction(
            code,
            (instruction_t){.opcode = DVAR,
                            .arg1 = add_declaration_to_data_segment(data, &decl->base)});
    else
        add_instruction(code, (instruction_t){.opcode = VAR, .arg1 = index});
    return first;
}

/** @brief Implements node_vtbl_t::analyze_reachability. */
static const lattice_element_t *
declarator_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    declarator_t *decl = (declarator_t *)node;
    node_t *initial = !decl->lazy && get_node_child_count(node) ? get_node_child(node, 0) : NULL;
    const lattice_element_t *value = decl->lazy ? make_top_element()
                                     : initial  ? visit_reachable_node(initial, state, collector)
                                                : make_null_element();
    if ((*state)->control_flow == FLOW_NORMAL)
        write_expression_binding(*state, decl, value, initial, node);
    return value;
}

/** @brief Virtual table for variable declarator operations. */
static node_vtbl_t vdeclr_vtbl = {
    .type = NODE_VARIABLE_DECLARATOR,
    .analyze_reachability = declarator_reachability,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"variable declarator",
    .get_data = vdeclr_get_data,
    .get_property_count = get_property_count_of_declarator,
    .get_property = get_property_of_declarator,
    .get_child_count = vdeclr_get_child_count,
    .get_child = vdeclr_get_child,
    .get_child_tag = vdeclr_get_child_tag,
    .insert_child_before = no_child_insertion,
    .replace_child = vdeclr_replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = execute_nothing,
    .generate_goat_code = vdeclr_generate_goat_code,
    .generate_indented_goat_code = vdeclr_generate_indented_goat_code,
    .generate_bytecode = vdeclr_generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_declarator,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

/** @brief Creates a new variable declarator node. */
static variable_declarator_t *create_variable_declarator_node(arena_t *arena,
                                                              const declarator_spec_t *spec) {
    variable_declarator_t *decl =
        (variable_declarator_t *)alloc_zeroed_from_arena(arena, sizeof(variable_declarator_t));
    decl->base.base.vtbl = &vdeclr_vtbl;
    decl->base.name = spec->name;
    decl->initial = spec->initial;
    return decl;
}

/** @brief A variable declaration statement containing multiple declarators. */
typedef struct {
    /** @brief Base statement structure. */
    statement_t base;

    /** @brief Array of variable declarators. */
    node_t **decl_list;

    /**
     * @brief Count of variable declarators.
     *
     * Must be at least 1 (empty declarations are not valid).
     */
    size_t decl_count;
} variable_declaration_t;

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t vdecln_get_child_count(const node_t *node) {
    const variable_declaration_t *root = (const variable_declaration_t *)node;
    return root->decl_count;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *vdecln_get_child(const node_t *node, size_t index) {
    const variable_declaration_t *decl = (const variable_declaration_t *)node;
    if (index >= decl->decl_count) {
        return NULL;
    }
    return decl->decl_list[index];
}

/** @brief Implements @ref node_vtbl_t::execute. */
static abstract_state_t *vdecln_execute(node_t *node, abstract_state_t *state, arena_t *arena) {
    const variable_declaration_t *decl = (const variable_declaration_t *)node;
    for (size_t index = 0; index < decl->decl_count; index++) {
        variable_declarator_t *vdr =
            (variable_declarator_t *)replacement_original(decl->decl_list[index]);
        if (vdr->initial) {
            const lattice_element_t *element = calculate_expression(vdr->initial, state, arena);
            if (state->control_flow != FLOW_NORMAL)
                break;
            write_expression_binding(state,
                                     &vdr->base,
                                     element,
                                     &vdr->initial->base,
                                     &vdr->base.base);
        } else {
            set_in_abstract_state(state, &vdr->base, make_null_element());
        }
    }
    return state;
}

/**
 * @brief Detects a for-header initializer whose declarators were replaced by side effects.
 *
 * A `for` header slot holds a single statement, so a preserved side effect cannot be emitted
 * alongside surviving declarators; such declarations keep their archived form. The same applies
 * when every declarator was replaced, because the slot would otherwise expand into several
 * statements.
 */
static bool for_header_has_replaced_declarators(const node_t *node,
                                                const node_t *const *decl_list,
                                                size_t decl_count) {
    const node_t *parent = node->parent;
    if (!parent || parent->vtbl->type != NODE_FOR || get_node_child(parent, 0) != node)
        return false;
    for (size_t index = 0; index < decl_count; index++)
        if (is_replacement(decl_list[index]))
            return true;
    return false;
}

/** @brief How many statements an optimized declaration expands to. */
typedef enum {
    DECLARATION_EMPTY,
    DECLARATION_SINGLE_STATEMENT,
    DECLARATION_MULTIPLE_STATEMENTS
} declaration_output_t;

static declaration_output_t declaration_output(const node_t *const *decl_list, size_t decl_count) {
    size_t statements = 0;
    bool kept = false;
    for (size_t index = 0; index < decl_count; index++) {
        if (is_deletion(decl_list[index]))
            continue;
        if (is_replacement(decl_list[index]))
            statements++;
        else
            kept = true;
    }
    if (kept)
        statements++;
    if (statements == 0)
        return DECLARATION_EMPTY;
    return statements == 1 ? DECLARATION_SINGLE_STATEMENT : DECLARATION_MULTIPLE_STATEMENTS;
}

/**
 * @brief Detects a declaration used as a single-statement slot of a branch.
 *
 * A branch may hold only one statement; an empty or multi-statement expansion must be wrapped in
 * braces to preserve control flow.
 */
static bool in_single_statement_slot(const node_t *node) {
    const node_t *parent = node->parent;
    if (!parent || parent->vtbl->type != NODE_IF_ELSE)
        return false;
    return get_node_child(parent, 1) == node || get_node_child(parent, 2) == node;
}

/** @brief Checks whether any declarator survives optimization. */
static bool has_kept_declarators(const node_t *const *decl_list, size_t decl_count) {
    for (size_t index = 0; index < decl_count; index++)
        if (!is_deletion(decl_list[index]) && !is_replacement(decl_list[index]))
            return true;
    return false;
}

/** @brief Emits a declaration's archived form as one statement, preserving its scope. */
static string_value_t generate_original_declaration(const node_t *const *decl_list,
                                                    size_t decl_count,
                                                    const gchar_t *keyword) {
    string_builder_t builder;
    init_string_builder(&builder, 0);
    append_string(&builder, keyword);
    for (size_t index = 0; index < decl_count; index++) {
        if (index > 0)
            append_static_string(&builder, U", ");
        string_value_t text = generate_goat_code_from_node(replacement_original(decl_list[index]));
        append_string_value(&builder, text);
        FREE_STRING(text);
    }
    return append_char(&builder, U';');
}

/** @brief Emits a declaration's archived form as one indented statement. */
static void generate_indented_original_declaration(const node_t *const *decl_list,
                                                   size_t decl_count,
                                                   const gchar_t *keyword,
                                                   source_builder_t *builder,
                                                   size_t indent) {
    add_formatted_source(builder, indent, (string_value_t){keyword, STRLEN(keyword), false});
    for (size_t index = 0; index < decl_count; index++) {
        if (index > 0)
            append_static_source(builder, U", ");
        generate_indented_goat_code_from_node(replacement_original(decl_list[index]),
                                              builder,
                                              indent);
    }
    append_static_source(builder, U";");
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t vdecln_generate_goat_code(const node_t *node) {
    const variable_declaration_t *decl = (const variable_declaration_t *)node;
    const node_t *const *children = (const node_t *const *)decl->decl_list;
    string_builder_t builder;
    init_string_builder(&builder, 0);
    if (for_header_has_replaced_declarators(node, children, decl->decl_count))
        return generate_original_declaration(children,
                                             decl->decl_count,
                                             declaration_keyword(node, false));
    declaration_output_t output = declaration_output(children, decl->decl_count);
    bool wrap = in_single_statement_slot(node) && output != DECLARATION_SINGLE_STATEMENT;
    if (wrap && output == DECLARATION_EMPTY)
        return STATIC_STRING(U"{ }");
    if (wrap && has_kept_declarators(children, decl->decl_count))
        return generate_original_declaration(children,
                                             decl->decl_count,
                                             declaration_keyword(node, false));
    if (wrap)
        append_static_string(&builder, U"{ ");
    bool pending = false, has_previous = false;
    string_value_t result = EMPTY_STRING_VALUE;
    for (size_t index = 0; index < decl->decl_count; index++) {
        node_t *child = decl->decl_list[index];
        if (is_deletion(child))
            continue;
        if (is_replacement(child)) {
            if (pending) {
                result = append_char(&builder, U';');
                pending = false;
            }
            if (has_previous)
                result = append_char(&builder, U' ');
            has_previous = true;
            string_value_t text = generate_goat_code_from_node(replacement_result(child));
            result = append_string_value(&builder, text);
            FREE_STRING(text);
        } else {
            if (!pending) {
                if (has_previous)
                    result = append_char(&builder, U' ');
                result = append_string(&builder, declaration_keyword(node, false));
                pending = true;
                has_previous = true;
            } else {
                result = append_static_string(&builder, U", ");
            }
            string_value_t text = vdeclr_generate_goat_code(child);
            result = append_string_value(&builder, text);
            FREE_STRING(text);
        }
    }
    if (pending)
        result = append_char(&builder, U';');
    if (wrap)
        result = append_static_string(&builder, U" }");
    return result;
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
vdecln_generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const variable_declaration_t *decl = (const variable_declaration_t *)node;
    const node_t *const *children = (const node_t *const *)decl->decl_list;
    if (for_header_has_replaced_declarators(node, children, decl->decl_count)) {
        generate_indented_original_declaration(children,
                                               decl->decl_count,
                                               declaration_keyword(node, false),
                                               builder,
                                               indent);
        return;
    }
    declaration_output_t output = declaration_output(children, decl->decl_count);
    bool wrap = in_single_statement_slot(node) && output != DECLARATION_SINGLE_STATEMENT;
    if (wrap && output == DECLARATION_EMPTY) {
        append_static_source(builder, U"{ }");
        return;
    }
    if (wrap && has_kept_declarators(children, decl->decl_count)) {
        generate_indented_original_declaration(children,
                                               decl->decl_count,
                                               declaration_keyword(node, false),
                                               builder,
                                               indent);
        return;
    }
    if (wrap)
        append_static_source(builder, U"{");
    bool pending = false;
    for (size_t index = 0; index < decl->decl_count; index++) {
        node_t *child = decl->decl_list[index];
        if (is_deletion(child))
            continue;
        if (is_replacement(child)) {
            if (pending) {
                append_static_source(builder, U";");
                pending = false;
            }
            generate_indented_goat_code_from_node(replacement_result(child), builder, indent);
        } else {
            if (!pending) {
                const gchar_t *keyword = declaration_keyword(node, false);
                add_formatted_source(builder,
                                     indent,
                                     (string_value_t){keyword, STRLEN(keyword), false});
                pending = true;
            } else {
                append_static_source(builder, U", ");
            }
            vdeclr_generate_indented_goat_code(child, builder, indent);
        }
    }
    if (pending)
        append_static_source(builder, U";");
    if (wrap)
        add_static_source(builder, indent - 1, U"}");
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t
vdecln_generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    instr_index_t first = get_next_instruction_index(code);
    for (size_t i = 0; i < get_node_child_count(node); i++)
        generate_bytecode_from_node(get_node_child(node, i), code, data);
    return first;
}

static bool vdecln_replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    variable_declaration_t *decl = (variable_declaration_t *)node;
    for (size_t i = 0; i < decl->decl_count; i++) {
        if (decl->decl_list[i] == old_child) {
            decl->decl_list[i] = new_child;
            return true;
        }
    }
    return false;
}

/** @brief Virtual table for variable declaration nodes. */
static node_vtbl_t vdecln_vtbl = {
    .type = NODE_VARIABLE_DECLARATION,
    .analyze_reachability = visit_reachable_children,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"variable declaration",
    .get_data = no_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = vdecln_get_child_count,
    .get_child = vdecln_get_child,
    .get_child_tag = no_tags,
    .insert_child_before = no_child_insertion,
    .replace_child = vdecln_replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = vdecln_execute,
    .generate_goat_code = vdecln_generate_goat_code,
    .generate_indented_goat_code = vdecln_generate_indented_goat_code,
    .generate_bytecode = vdecln_generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_declarations,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

node_t *
create_variable_declaration_node(arena_t *arena, declarator_spec_t **decl_list, size_t decl_count) {
    assert(decl_count > 0);
    variable_declaration_t *node =
        (variable_declaration_t *)alloc_zeroed_from_arena(arena, sizeof(variable_declaration_t));
    node->base.base.vtbl = &vdecln_vtbl;
    node->decl_list =
        (node_t **)alloc_from_arena(arena, decl_count * sizeof(variable_declarator_t *));
    node->decl_count = decl_count;

    for (size_t index = 0; index < decl_count; index++) {
        node->decl_list[index] = (node_t *)create_variable_declarator_node(arena, decl_list[index]);
    }

    return &node->base.base;
}

/**
 * @brief A constant declaration in the abstract syntax tree.
 *
 * Every constant has an initializer. Lazy bindings defer evaluation until their first read.
 */
typedef struct {
    /** @brief Base declarator structure. */
    declarator_t base;

    /**
     * @brief Initializer expression for the constant.
     *
     * Required for both eager and lazy constants.
     */
    expression_t *initial;
} constant_declarator_t;

/** @brief Implements node_vtbl_t::replace_child for the expression slot. */
static bool cdeclr_replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    constant_declarator_t *owner = (constant_declarator_t *)node;
    if (!owner->initial || (node_t *)owner->initial != old_child
        || !is_expression(new_child->vtbl->type))
        return false;
    owner->initial = (expression_t *)new_child;
    return true;
}

/** @brief Implements @ref node_vtbl_t::get_data. */
static node_display_value_t cdeclr_get_data(const node_t *node) {
    const constant_declarator_t *decl = (const constant_declarator_t *)node;
    return (node_display_value_t){.text = VIEW_TO_VALUE(decl->base.name),
                                  .kind = NODE_DISPLAY_VALUE_PLAIN};
}

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t cdeclr_get_child_count(const node_t *node) {
    return 1;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *cdeclr_get_child(const node_t *node, size_t index) {
    const constant_declarator_t *decl = (const constant_declarator_t *)node;
    if (index == 0) {
        return &decl->initial->base;
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::get_child_tag. */
static const gchar_t *cdeclr_get_child_tag(const node_t *node, size_t index) {
    if (index == 0) {
        return U"initial";
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t cdeclr_generate_goat_code(const node_t *node) {
    const constant_declarator_t *decl = (const constant_declarator_t *)node;
    string_builder_t builder;
    string_value_t initial_as_string = generate_goat_code_from_expression(decl->initial);
    init_string_builder(&builder, decl->base.name.length + 3 + initial_as_string.length);
    append_string_view(&builder, decl->base.name);
    append_static_string(&builder, U" = ");
    string_value_t value = append_string_value(&builder, initial_as_string);
    FREE_STRING(initial_as_string);
    return value;
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
cdeclr_generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const constant_declarator_t *decl = (const constant_declarator_t *)node;
    append_formatted_source(builder, VIEW_TO_VALUE(decl->base.name));
    append_static_source(builder, U" = ");
    generate_indented_goat_code_from_expression(decl->initial, builder, indent);
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t
cdeclr_generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const constant_declarator_t *decl = (const constant_declarator_t *)node;
    instr_index_t first;
    if (decl->base.lazy) {
        first = add_instruction(code, (instruction_t){.opcode = LAZY});
        generate_bytecode_from_expression(decl->initial, code, data);
        add_instruction(code, (instruction_t){.opcode = RET});
        get_instruction(code, first)->arg1 = get_next_instruction_index(code);
    } else {
        first = generate_bytecode_from_expression(decl->initial, code, data);
    }
    uint32_t index = add_string_to_data_segment_ex(data, decl->base.name);
    if (decl->base.modifier != ACCESS_FILE)
        add_instruction(
            code,
            (instruction_t){.opcode = DCONST,
                            .arg1 = add_declaration_to_data_segment(data, &decl->base)});
    else
        add_instruction(code, (instruction_t){.opcode = CONST, .arg1 = index});
    return first;
}

/** @brief Virtual table for constant declarator operations. */
static node_vtbl_t cdeclr_vtbl = {
    .type = NODE_CONSTANT_DECLARATOR,
    .analyze_reachability = declarator_reachability,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"constant declarator",
    .get_data = cdeclr_get_data,
    .get_property_count = get_property_count_of_declarator,
    .get_property = get_property_of_declarator,
    .get_child_count = cdeclr_get_child_count,
    .get_child = cdeclr_get_child,
    .get_child_tag = cdeclr_get_child_tag,
    .insert_child_before = no_child_insertion,
    .replace_child = cdeclr_replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = execute_nothing,
    .generate_goat_code = cdeclr_generate_goat_code,
    .generate_indented_goat_code = cdeclr_generate_indented_goat_code,
    .generate_bytecode = cdeclr_generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_declarator,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

/** @brief Creates a new constant declarator AST node. */
static constant_declarator_t *create_constant_declarator_node(arena_t *arena,
                                                              const declarator_spec_t *spec) {
    assert(spec->initial != NULL);

    constant_declarator_t *decl =
        (constant_declarator_t *)alloc_zeroed_from_arena(arena, sizeof(constant_declarator_t));
    decl->base.base.vtbl = &cdeclr_vtbl;
    decl->base.name = spec->name;
    decl->initial = spec->initial;
    return decl;
}

/**
 * @brief A constant declaration statement in the abstract syntax tree.
 *
 * Each declarator owns its initializer, including in comma-separated declarations.
 */
typedef struct {
    /** @brief Base statement structure. */
    statement_t base;

    /** @brief Array of constant declarators. */
    node_t **decl_list;

    /** @brief Count of constant declarators. */
    size_t decl_count;
} constant_declaration_t;

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t cdecln_get_child_count(const node_t *node) {
    const constant_declaration_t *root = (const constant_declaration_t *)node;
    return root->decl_count;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *cdecln_get_child(const node_t *node, size_t index) {
    const constant_declaration_t *decl = (const constant_declaration_t *)node;
    if (index >= decl->decl_count) {
        return NULL;
    }
    return decl->decl_list[index];
}

/** @brief Implements @ref node_vtbl_t::execute. */
static abstract_state_t *cdecln_execute(node_t *node, abstract_state_t *state, arena_t *arena) {
    const constant_declaration_t *decl = (const constant_declaration_t *)node;
    for (size_t index = 0; index < decl->decl_count; index++) {
        constant_declarator_t *cdr =
            (constant_declarator_t *)replacement_original(decl->decl_list[index]);
        const lattice_element_t *element =
            cdr->base.lazy ? make_top_element() : calculate_expression(cdr->initial, state, arena);
        if (state->control_flow != FLOW_NORMAL)
            break;
        write_expression_binding(state,
                                 &cdr->base,
                                 element,
                                 cdr->base.lazy ? NULL : &cdr->initial->base,
                                 &cdr->base.base);
    }
    return state;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t cdecln_generate_goat_code(const node_t *node) {
    const constant_declaration_t *decl = (const constant_declaration_t *)node;
    const node_t *const *children = (const node_t *const *)decl->decl_list;
    string_builder_t builder;
    init_string_builder(&builder, 0);
    if (for_header_has_replaced_declarators(node, children, decl->decl_count))
        return generate_original_declaration(children,
                                             decl->decl_count,
                                             declaration_keyword(node, true));
    declaration_output_t output = declaration_output(children, decl->decl_count);
    bool wrap = in_single_statement_slot(node) && output != DECLARATION_SINGLE_STATEMENT;
    if (wrap && output == DECLARATION_EMPTY)
        return STATIC_STRING(U"{ }");
    if (wrap && has_kept_declarators(children, decl->decl_count))
        return generate_original_declaration(children,
                                             decl->decl_count,
                                             declaration_keyword(node, true));
    if (wrap)
        append_static_string(&builder, U"{ ");
    bool pending = false, has_previous = false;
    string_value_t result = EMPTY_STRING_VALUE;
    for (size_t index = 0; index < decl->decl_count; index++) {
        node_t *child = decl->decl_list[index];
        if (is_deletion(child))
            continue;
        if (is_replacement(child)) {
            if (pending) {
                result = append_char(&builder, U';');
                pending = false;
            }
            if (has_previous)
                result = append_char(&builder, U' ');
            has_previous = true;
            string_value_t text = generate_goat_code_from_node(replacement_result(child));
            result = append_string_value(&builder, text);
            FREE_STRING(text);
        } else {
            if (!pending) {
                if (has_previous)
                    result = append_char(&builder, U' ');
                result = append_string(&builder, declaration_keyword(node, true));
                pending = true;
                has_previous = true;
            } else {
                result = append_static_string(&builder, U", ");
            }
            string_value_t text = cdeclr_generate_goat_code(child);
            result = append_string_value(&builder, text);
            FREE_STRING(text);
        }
    }
    if (pending)
        result = append_char(&builder, U';');
    if (wrap)
        result = append_static_string(&builder, U" }");
    return result;
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
cdecln_generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const constant_declaration_t *decl = (const constant_declaration_t *)node;
    const node_t *const *children = (const node_t *const *)decl->decl_list;
    if (for_header_has_replaced_declarators(node, children, decl->decl_count)) {
        generate_indented_original_declaration(children,
                                               decl->decl_count,
                                               declaration_keyword(node, true),
                                               builder,
                                               indent);
        return;
    }
    declaration_output_t output = declaration_output(children, decl->decl_count);
    bool wrap = in_single_statement_slot(node) && output != DECLARATION_SINGLE_STATEMENT;
    if (wrap && output == DECLARATION_EMPTY) {
        append_static_source(builder, U"{ }");
        return;
    }
    if (wrap && has_kept_declarators(children, decl->decl_count)) {
        generate_indented_original_declaration(children,
                                               decl->decl_count,
                                               declaration_keyword(node, true),
                                               builder,
                                               indent);
        return;
    }
    if (wrap)
        append_static_source(builder, U"{");
    bool pending = false;
    for (size_t index = 0; index < decl->decl_count; index++) {
        node_t *child = decl->decl_list[index];
        if (is_deletion(child))
            continue;
        if (is_replacement(child)) {
            if (pending) {
                append_static_source(builder, U";");
                pending = false;
            }
            generate_indented_goat_code_from_node(replacement_result(child), builder, indent);
        } else {
            if (!pending) {
                const gchar_t *keyword = declaration_keyword(node, true);
                add_formatted_source(builder,
                                     indent,
                                     (string_value_t){keyword, STRLEN(keyword), false});
                pending = true;
            } else {
                append_static_source(builder, U", ");
            }
            cdeclr_generate_indented_goat_code(child, builder, indent);
        }
    }
    if (pending)
        append_static_source(builder, U";");
    if (wrap)
        add_static_source(builder, indent - 1, U"}");
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t
cdecln_generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    instr_index_t first = get_next_instruction_index(code);
    for (size_t i = 0; i < get_node_child_count(node); i++)
        generate_bytecode_from_node(get_node_child(node, i), code, data);
    return first;
}

static bool cdecln_replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    constant_declaration_t *decl = (constant_declaration_t *)node;
    for (size_t i = 0; i < decl->decl_count; i++) {
        if (decl->decl_list[i] == old_child) {
            decl->decl_list[i] = new_child;
            return true;
        }
    }
    return false;
}

/** @brief Virtual table for constant declaration nodes. */
static node_vtbl_t cdecln_vtbl = {
    .type = NODE_CONSTANT_DECLARATION,
    .analyze_reachability = visit_reachable_children,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"constant declaration",
    .get_data = no_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = cdecln_get_child_count,
    .get_child = cdecln_get_child,
    .get_child_tag = no_tags,
    .insert_child_before = no_child_insertion,
    .replace_child = cdecln_replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = cdecln_execute,
    .generate_goat_code = cdecln_generate_goat_code,
    .generate_indented_goat_code = cdecln_generate_indented_goat_code,
    .generate_bytecode = cdecln_generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_declarations,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

node_t *
create_constant_declaration_node(arena_t *arena, declarator_spec_t **decl_list, size_t decl_count) {
    assert(decl_count > 0);
    constant_declaration_t *node =
        (constant_declaration_t *)alloc_zeroed_from_arena(arena, sizeof(constant_declaration_t));
    node->base.base.vtbl = &cdecln_vtbl;
    node->decl_list =
        (node_t **)alloc_from_arena(arena, decl_count * sizeof(constant_declarator_t *));
    node->decl_count = decl_count;

    for (size_t index = 0; index < decl_count; index++) {
        node->decl_list[index] = (node_t *)create_constant_declarator_node(arena, decl_list[index]);
    }

    return &node->base.base;
}

variable_declaration_pair_t create_synthetic_variable_declaration_node(arena_t *arena,
                                                                       string_view_t name) {
    variable_declarator_t *declarator =
        (variable_declarator_t *)alloc_zeroed_from_arena(arena, sizeof(variable_declarator_t));
    declarator->base.base.vtbl = &vdeclr_vtbl;
    declarator->base.name = name;
    declarator->initial = NULL;

    variable_declaration_t *declaration =
        (variable_declaration_t *)alloc_zeroed_from_arena(arena, sizeof(variable_declaration_t));
    declaration->base.base.vtbl = &vdecln_vtbl;
    declaration->decl_list =
        (node_t **)alloc_from_arena(arena, sizeof(variable_declarator_t *) * 1);
    declaration->decl_list[0] = (node_t *)declarator;
    declaration->decl_count = 1;

    return (variable_declaration_pair_t){.declaration = &declaration->base.base,
                                         .declarator = &declarator->base};
}

constant_declaration_pair_t create_synthetic_constant_declaration_node(arena_t *arena,
                                                                       string_view_t name,
                                                                       expression_t *initial) {
    assert(initial != NULL);
    constant_declarator_t *declarator =
        (constant_declarator_t *)alloc_zeroed_from_arena(arena, sizeof(constant_declarator_t));
    declarator->base.base.vtbl = &cdeclr_vtbl;
    declarator->base.name = name;
    declarator->initial = initial;

    constant_declaration_t *declaration =
        (constant_declaration_t *)alloc_zeroed_from_arena(arena, sizeof(constant_declaration_t));
    declaration->base.base.vtbl = &cdecln_vtbl;
    declaration->decl_list =
        (node_t **)alloc_from_arena(arena, sizeof(constant_declarator_t *) * 1);
    declaration->decl_list[0] = (node_t *)declarator;
    declaration->decl_count = 1;

    return (constant_declaration_pair_t){.declaration = &declaration->base.base,
                                         .declarator = &declarator->base};
}

/** @brief Invalid name used by the built-in declarator singleton. */
static gchar_t builtin_declarator_name_data[] = U"*";

/**
 * @brief Singleton fake declarator for built-in names.
 *
 * Used as a non-NULL declaration target for runtime-provided names such as built-in functions and
 * constants.
 */
static declarator_t builtin_declarator = {
    .base = {.vtbl = &cdeclr_vtbl, .parent = NULL, .position = NULL, .scope = NULL, .id = 0},
    .name = {.data = U"*", .length = 1}};

const declarator_t *get_builtin_declarator() {
    return &builtin_declarator;
}

bool is_arguments_name(string_view_t name) {
    return name.length == 9 && name.data && !MEMCMP(name.data, U"arguments", 9);
}

bool is_launch_constant_name(string_view_t name) {
    return (name.length == 8 && !MEMCMP(name.data, U"__main__", 8))
           || (name.length == 7 && !MEMCMP(name.data, U"__dir__", 7));
}
