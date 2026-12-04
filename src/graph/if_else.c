/**
 * @file if_else.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the if-else statement node.
 */

#include "analysis/abstract_state.h"
#include "analysis/c_body.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "analysis/simplification.h"
#include "codegen/c_control.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "comparison.h"
#include "expression.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"
#include "replacement.h"
#include "statement.h"

/** @brief Implements node_vtbl_t::can_generate_c_code for a complete numeric body. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    if (!context || !context->graph)
        return false;
    const lattice_element_t *condition = c_expression_constant(context, get_node_child(node, 0));
    abstract_truth_t truth = condition ? lattice_truth(condition) : ABSTRACT_EITHER;
    if (truth == ABSTRACT_TRUE || truth == ABSTRACT_FALSE) {
        const node_t *chosen = get_node_child(node, truth == ABSTRACT_TRUE ? 1 : 2);
        return !chosen || c_body_node_supported(chosen, context);
    }
    return c_body_children(node, value, context);
}

/** @brief AST node representing an if-else statement. */
typedef struct {
    /** @brief Base statement structure. */
    statement_t base;

    /** @brief Condition expression of the if statement. */
    expression_t *condition;

    /** @brief EITHER until the reachability pass proves otherwise. */
    abstract_truth_t condition_truth;

    /** @brief Statement executed when the condition is true. */
    statement_t *true_branch;

    /**
     * @brief Statement executed when the condition is false.
     *
     * This branch is optional and can be `NULL` when the `if` statement has no `else` clause.
     */
    statement_t *false_branch;
} if_else_t;

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t get_child_count(const node_t *node) {
    const if_else_t *stmt = (const if_else_t *)node;
    return stmt->false_branch != NULL ? 3 : 2;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *get_child(const node_t *node, size_t index) {
    const if_else_t *stmt = (const if_else_t *)node;
    switch (index) {
        case 0:
            return &stmt->condition->base;
        case 1:
            return &stmt->true_branch->base;
        case 2:
            if (stmt->false_branch) {
                return &stmt->false_branch->base;
            }
        default:
            return NULL;
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::get_child_tag. */
static const gchar_t *get_child_tag(const node_t *node, size_t index) {
    const if_else_t *stmt = (const if_else_t *)node;
    switch (index) {
        case 0:
            return U"condition";
        case 1:
            return U"true";
        case 2:
            if (stmt->false_branch) {
                return U"false";
            }
        default:
            return NULL;
    }
}

/**
 * @brief Models the branch's effect on values during abstract interpretation.
 *
 * This execute method updates state and collects joins; the separate
 * analyze_reachability method below attaches immediate dead-code proofs to the
 * AST. Both evaluate the condition before choosing or cloning branch states.
 * An absent else retains the facts implied by the false comparison.
 * The merged contents replace *state in place because this interface receives
 * a state pointer, not the replaceable pointer slot used by reachability.
 */
static abstract_state_t *execute(node_t *node, abstract_state_t *state, arena_t *arena) {
    const if_else_t *stmt = (const if_else_t *)node;
    if (state->control_flow != FLOW_NORMAL)
        return state;
    const lattice_element_t *condition = calculate_expression(stmt->condition, state, arena);
    if (state->control_flow != FLOW_NORMAL)
        return state;
    abstract_truth_t truth = lattice_truth(condition);
    if (truth == ABSTRACT_NEVER) {
        state->control_flow = FLOW_UNREACHABLE;
    } else if (truth == ABSTRACT_TRUE) {
        execute_statement(stmt->true_branch, state, arena);
    } else if (truth == ABSTRACT_FALSE) {
        if (stmt->false_branch)
            execute_statement(stmt->false_branch, state, arena);
    } else {
        abstract_state_t *left = clone_abstract_state(state);
        abstract_state_t *right = clone_abstract_state(state);
        refine_integer_comparison_branches(&stmt->condition->base, left, right);
        execute_statement(stmt->true_branch, left, arena);
        if (stmt->false_branch)
            execute_statement(stmt->false_branch, right, arena);
        abstract_state_t *merged = join_abstract_states(left, right);
        /* Keep the address held by expression/block callers alive. */
        abstract_state_t previous = *state;
        *state = *merged;
        *merged = previous;
        destroy_abstract_state(merged);
        destroy_abstract_state(left);
        destroy_abstract_state(right);
        if (state->control_flow == FLOW_NORMAL)
            collect_joined_abstract_state(state, node);
    }
    return state;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const if_else_t *stmt = (const if_else_t *)node;
    string_builder_t builder;
    init_string_builder(&builder, 32);
    append_static_string(&builder, U"if (");
    string_value_t cs = generate_goat_code_from_expression(stmt->condition);
    append_string_value(&builder, cs);
    FREE_STRING(cs);
    append_static_string(&builder, U") ");
    string_value_t tbs = generate_goat_code_from_statement(stmt->true_branch);
    append_string_value(&builder, tbs);
    FREE_STRING(tbs);
    if (stmt->false_branch) {
        append_static_string(&builder, U" else ");
        string_value_t fbs = generate_goat_code_from_statement(stmt->false_branch);
        append_string_value(&builder, fbs);
        FREE_STRING(fbs);
    }
    return append_static_string(&builder, U"");
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const if_else_t *stmt = (const if_else_t *)node;
    if (node->parent && node->parent->vtbl->type == NODE_IF_ELSE) {
        append_static_source(builder, U"if ("); // `else if` combination
        indent--;
    } else {
        add_static_source(builder, indent, U"if (");
    }
    generate_indented_goat_code_from_expression(stmt->condition, builder, indent);
    append_static_source(builder, U") ");
    generate_indented_goat_code_from_statement(stmt->true_branch, builder, indent + 1);
    if (stmt->false_branch) {
        add_static_source(builder, indent, U"else ");
        generate_indented_goat_code_from_statement(stmt->false_branch, builder, indent + 1);
    }
}

/** @brief Literal conditions have no effects and need not be evaluated. */
static bool is_literal_condition(const node_t *node) {
    switch (node->vtbl->type) {
        case NODE_NULL:
        case NODE_TRUE:
        case NODE_FALSE:
        case NODE_INTEGER:
        case NODE_REAL:
        case NODE_STATIC_STRING:
            return true;
        case NODE_EXPRESSION_PARENTHESIZED:
            return is_literal_condition(get_node_child(node, 0));
        default:
            return false;
    }
}

/**
 * @brief Emits only proven reachable branches while preserving condition effects.
 *
 * A known truth value is not proof that evaluating the condition is dispensable:
 * assignments and calls must still run. Only literal conditions can be skipped
 * here; other conditions are evaluated and their unused result is popped.
 * ABSTRACT_NEVER keeps the condition's code but emits neither branch because
 * evaluation does not reach a normal boolean decision. An unknown condition
 * retains the ordinary conditional jump and both possible continuations.
 */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const if_else_t *stmt = (const if_else_t *)node;
    instr_index_t first = get_next_instruction_index(code);
    if (stmt->condition_truth != ABSTRACT_EITHER) {
        if (stmt->condition_truth == ABSTRACT_NEVER) {
            return generate_bytecode_from_expression(stmt->condition, code, data);
        }
        if (!is_literal_condition(&stmt->condition->base)) {
            generate_bytecode_from_expression(stmt->condition, code, data);
            add_instruction(code, (instruction_t){.opcode = POP});
        }
        if (stmt->condition_truth == ABSTRACT_TRUE) {
            generate_bytecode_from_statement(stmt->true_branch, code, data);
        } else if (stmt->false_branch) {
            generate_bytecode_from_statement(stmt->false_branch, code, data);
        }
        return first;
    }
    generate_bytecode_from_expression(stmt->condition, code, data);
    instr_index_t jif_index = add_instruction(code, (instruction_t){.opcode = JIF});
    generate_bytecode_from_statement(stmt->true_branch, code, data);
    if (stmt->false_branch) {
        instr_index_t jump_index = add_instruction(code, (instruction_t){.opcode = JUMP});
        get_instruction(code, jif_index)->arg1 = get_next_instruction_index(code);
        generate_bytecode_from_statement(stmt->false_branch, code, data);
        get_instruction(code, jump_index)->arg1 = get_next_instruction_index(code);
    } else {
        get_instruction(code, jif_index)->arg1 = get_next_instruction_index(code);
    }
    return first;
}

/**
 * @brief Marks impossible branches using the state at this exact execution point.
 *
 * Visiting the condition first preserves assignments, calls and early returns.
 * If it ends normal control flow, neither branch can start. A known true/false
 * value visits only the selected branch and marks the other subtree dead.
 *
 * Otherwise each branch receives a clone of the post-condition state. Both
 * clones can refine a lexical integer using the comparison outcome. Joining keeps current values
 * from continuing paths; a returning branch cannot constrain the next statement. The join owns a
 * new state, so this method destroys both clones and the old incoming state, then replaces the
 * caller's slot. The result is TOP because the if statement communicates its effects through state,
 * not an expression value.
 */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    const lattice_element_t *condition =
        visit_reachable_node(get_node_child(node, 0), state, collector);
    node_t *yes = get_node_child(node, 1);
    node_t *no = get_node_child_count(node) == 3 ? get_node_child(node, 2) : NULL;
    if ((*state)->control_flow != FLOW_NORMAL) {
        set_if_else_condition_truth(node, ABSTRACT_NEVER);
        mark_unreachable_subtree(yes, collector);
        if (no)
            mark_unreachable_subtree(no, collector);
        return make_top_element();
    }
    abstract_truth_t truth = lattice_truth(condition);
    set_if_else_condition_truth(node, truth);
    if (truth == ABSTRACT_TRUE) {
        if (no)
            mark_unreachable_subtree(no, collector);
        visit_reachable_node(yes, state, collector);
    } else if (truth == ABSTRACT_FALSE) {
        mark_unreachable_subtree(yes, collector);
        if (no)
            visit_reachable_node(no, state, collector);
    } else {
        abstract_state_t *left = clone_abstract_state(*state);
        abstract_state_t *right = clone_abstract_state(*state);
        refine_integer_comparison_branches(get_node_child(node, 0), left, right);
        visit_reachable_node(yes, &left, collector);
        if (no)
            visit_reachable_node(no, &right, collector);
        abstract_state_t *merged = join_abstract_states(left, right);
        destroy_abstract_state(left);
        destroy_abstract_state(right);
        destroy_abstract_state(*state);
        *state = merged;
    }
    return make_top_element();
}

/** @brief Implements node_vtbl_t::replace_child with expression/statement checks. */
static bool replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    if_else_t *stmt = (if_else_t *)node;
    if ((node_t *)stmt->condition == old_child && is_expression(new_child->vtbl->type)) {
        stmt->condition = (expression_t *)new_child;
        return true;
    }
    if (!is_statement(new_child->vtbl->type) && !is_branch_or_loop(new_child->vtbl->type))
        return false;
    if ((node_t *)stmt->true_branch == old_child)
        stmt->true_branch = (statement_t *)new_child;
    else if (stmt->false_branch && (node_t *)stmt->false_branch == old_child)
        stmt->false_branch = (statement_t *)new_child;
    else
        return false;
    return true;
}

/**
 * @brief Replaces an if with its selected branch only when its condition is disposable.
 *
 * Reachability alone cannot justify deleting side effects. can_discard_expression()
 * must first approve removing the condition; then a pointwise truth proof selects
 * the replacement. A proven false if without an else becomes an empty statement.
 * Unknown or non-continuing conditions leave this node intact.
 */
static node_t *simplify(node_t *node, arena_t *arena) {
    if_else_t *stmt = (if_else_t *)node;
    if (!can_discard_expression((node_t *)stmt->condition))
        return node;
    abstract_truth_t truth = stmt->condition_truth;
    if (truth == ABSTRACT_EITHER) {
        const expression_t *condition =
            (const expression_t *)replacement_result((node_t *)stmt->condition);
        if (condition->immediate_value) {
            truth = lattice_truth(condition->immediate_value);
        } else {
            /* Only a literal can be discardable without a pointwise proof. */
            abstract_state_t *state = create_abstract_state(arena);
            truth = lattice_truth(calculate_node((node_t *)condition, state, arena));
            destroy_abstract_state(state);
        }
    }
    if (truth == ABSTRACT_TRUE)
        return (node_t *)stmt->true_branch;
    if (truth != ABSTRACT_FALSE)
        return node;
    if (stmt->false_branch)
        return (node_t *)stmt->false_branch;
    node_t *empty = (node_t *)create_statement_expression_node(arena, NULL);
    empty->scope = node->scope;
    empty->position = node->position;
    empty->flags = NODE_FLAG_PURE;
    return empty;
}

/** @brief Virtual table for if-else nodes. */
static node_vtbl_t if_else_vtbl = {
    .type = NODE_IF_ELSE,
    .analyze_reachability = analyze_reachability,
    .is_pure = children_are_pure,
    .simplify = simplify,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"if-else",
    .get_data = no_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = get_child_count,
    .get_child = get_child,
    .get_child_tag = get_child_tag,
    .insert_child_before = no_child_insertion,
    .replace_child = replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = execute,
    .generate_goat_code = generate_goat_code,
    .generate_indented_goat_code = generate_indented_goat_code,
    .generate_bytecode = generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_if,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

node_t *create_if_else_node(arena_t *arena,
                            expression_t *condition,
                            statement_t *true_branch,
                            statement_t *false_branch) {
    if_else_t *stmt = (if_else_t *)alloc_zeroed_from_arena(arena, sizeof(if_else_t));
    stmt->base.base.vtbl = &if_else_vtbl;
    stmt->condition = condition;
    stmt->condition_truth = ABSTRACT_EITHER;
    stmt->true_branch = true_branch;
    stmt->false_branch = false_branch;
    return &stmt->base.base;
}

void set_if_else_condition_truth(node_t *node, abstract_truth_t truth) {
    ((if_else_t *)node)->condition_truth = truth;
}
