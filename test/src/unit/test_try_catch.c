/** @file test_try_catch.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Direct AST tests before try/catch parser integration.
 */
#include "analysis/abstract_state.h"
#include "codegen/linker.h"
#include "codegen/source_builder.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "graph/scope.h"
#include "graph/statement.h"
#include "graph/statement_list.h"
#include "graph/visualization.h"
#include "lib/collections/linked_list.h"
#include "lib/memory/allocate.h"
#include "model/context.h"
#include "model/object.h"
#include "model/thread.h"
#include "test_macro.h"
#include "vm/vm.h"

#include <stdio.h>

static statement_list_t *block(arena_t *arena, node_t *child) {
    list_t *list = create_linked_list(arena);
    if (child)
        append_item_to_linked_list(list, (value_t){.ptr = child});
    statement_list_t *node = create_statement_list_node(arena);
    fill_statement_list_node(node, list);
    return node;
}

bool test_try_catch_structure(void) {
    arena_t *arena = create_arena(8);
    statement_t *body =
        create_statement_expression_node(arena, (expression_t *)create_integer_node(arena, 1));
    statement_list_t *handler = block(arena, NULL);
    gchar_t name[] = U"error_extra";
    node_t *node = create_try_catch_node(arena, body, (string_view_t){name, 5}, handler);
    name[0] = U'X';
    ASSERT(is_statement(node->vtbl->type));
    ASSERT(!is_expression(node->vtbl->type));
    ASSERT(get_node_child_count(node) == 2);
    ASSERT(get_node_child(node, 0) == &body->base
           && get_node_child(node, 1) == &handler->base.base);
    ASSERT(!get_node_child(node, 2) && !get_node_child(node, SIZE_MAX));
    ASSERT(!STRCMP(get_node_child_tag(node, 0), U"try"));
    ASSERT(!STRCMP(get_node_child_tag(node, 1), U"catch"));
    ASSERT(!get_node_child_tag(node, 2));
    node_display_value_t display = get_node_data(node);
    ASSERT(!STRCMP(display.text.data, U"error"));
    ASSERT(!display.text.should_free);
    string_value_t source = generate_goat_code_from_node(node);
    ASSERT(!STRCMP(source.data, U"try 1; catch (error) { }"));
    FREE_STRING(source);
    source_builder_t *builder = create_source_builder();
    generate_indented_goat_code_from_node(node, builder, 0);
    source = build_source(builder);
    ASSERT(STRSTR(source.data, U"try\n") && STRSTR(source.data, U"catch (error) { }"));
    FREE_STRING(source);
    destroy_source_builder(builder);
    node->id = 1;
    body->base.id = 2;
    get_node_child(&body->base, 0)->id = 3;
    handler->base.base.id = 4;
    scope_t *scope = create_scope(arena, NULL);
    node->scope = body->base.scope = get_node_child(&body->base, 0)->scope =
        handler->base.base.scope = scope;
    source = generate_graph_dot(node);
    ASSERT(STRSTR(source.data, U"try-catch") && STRSTR(source.data, U"error"));
    FREE_STRING(source);
    ASSERT(!can_generate_c_code_from_node(node, NULL));
    function_summary_t summary = {0};
    c_generation_context_t context = {.summary = &summary};
    c_generated_expression_t generated = generate_c_code_from_node(node, &context);
    ASSERT(!generated.success && context.status == C_GENERATION_UNSUPPORTED);
    statement_t *empty_body = create_statement_expression_node(arena, &block(arena, NULL)->base);
    node_t *empty =
        create_try_catch_node(arena, empty_body, (string_view_t){U"e", 1}, block(arena, NULL));
    node_t *nested = create_try_catch_node(arena,
                                           (statement_t *)empty,
                                           (string_view_t){U"outer", 5},
                                           block(arena, NULL));
    source = generate_goat_code_from_node(nested);
    ASSERT(!STRCMP(source.data, U"try try { } catch (e) { } catch (outer) { }"));
    FREE_STRING(source);
    builder = create_source_builder();
    generate_indented_goat_code_from_node(empty, builder, 0);
    source = build_source(builder);
    ASSERT(!STRCMP(source.data, U"try { }\ncatch (e) { }\n"));
    FREE_STRING(source);
    destroy_source_builder(builder);
    node_t *container = &block(arena, &body->base)->base.base;
    ASSERT(container->vtbl->insert_child_before(container, node, &body->base));
    ASSERT(get_node_child(container, 0) == node);
    destroy_arena(arena);
    return true;
}

/** @brief Emits a throwing test statement without adding a production throw AST node. */
static instr_index_t emit_throw(node_t *node, code_builder_t *code, data_builder_t *data) {
    instr_index_t first = add_instruction(code, (instruction_t){.opcode = ILOAD32, .arg1 = 5000});
    add_instruction(code, (instruction_t){.opcode = THROW});
    return first;
}

bool test_try_catch_bytecode(void) {
    for (int throws = 0; throws < 4; throws++) {
        arena_t *arena = create_arena(8);
        statement_t *body =
            create_statement_expression_node(arena, (expression_t *)create_integer_node(arena, 1));
        node_vtbl_t throwing = *body->base.vtbl;
        throwing.generate_bytecode = emit_throw;
        if (throws)
            body->base.vtbl = &throwing;
        /* Return in catch exposes the bound value through an actual function call. */
        node_t *ret =
            create_return_node(arena, create_variable_node(arena, (string_view_t){U"error", 5}));
        node_t *node =
            create_try_catch_node(arena, body, (string_view_t){U"error", 5}, block(arena, ret));
        if (throws == 2) {
            node = create_try_catch_node(arena,
                                         body,
                                         (string_view_t){U"error", 5},
                                         block(arena, NULL));
        } else if (throws == 3) {
            statement_t *again =
                create_statement_expression_node(arena,
                                                 (expression_t *)create_integer_node(arena, 1));
            again->base.vtbl = &throwing;
            node_t *inner = create_try_catch_node(arena,
                                                  body,
                                                  (string_view_t){U"inner", 5},
                                                  block(arena, &again->base));
            node = create_try_catch_node(arena,
                                         (statement_t *)inner,
                                         (string_view_t){U"error", 5},
                                         block(arena, ret));
        }
        code_builder_t *code = create_code_builder();
        data_builder_t *data = create_data_builder();
        add_instruction(code, (instruction_t){.opcode = ARG, .arg1 = 4});
        add_instruction(code, (instruction_t){.opcode = FUNC});
        add_instruction(code, (instruction_t){.opcode = CALL});
        add_instruction(code, (instruction_t){.opcode = END});
        instr_index_t start = generate_bytecode_from_node(node, code, data);
        ASSERT(start == 4 && get_instruction(code, start)->opcode == TRY);
        instr_index_t target = get_instruction(code, start)->arg1;
        ASSERT(get_instruction(code, target)->opcode == ENTER);
        ASSERT(get_instruction(code, target + 1)->opcode == VAR);
        add_instruction(code, (instruction_t){.opcode = ILOAD32, .arg1 = 7});
        add_instruction(code, (instruction_t){.opcode = RET});
        bytecode_t *bytecode = link_code_and_data(code, data);
        process_t *proc = create_process();
        context_t *initial = proc->main_thread->context;
        object_t *key = create_string_object(proc, (string_value_t){U"error", 5, false});
        ASSERT(create_object_property(initial->data, key, get_static_integer_object(99), false)
               == MSTAT_OK);
        DECREF(key);
        ASSERT(run(proc, bytecode) == 0);
        ASSERT(get_object_integer_value(get_object_property(initial->data, key)).value == 99);
        ASSERT(proc->main_thread->context == initial);
        ASSERT(proc->main_thread->data_stack->size == 1);
        ASSERT(
            get_object_integer_value(peek_object_from_stack(proc->main_thread->data_stack, 0)).value
            == ((throws == 1 || throws == 3) ? 5000 : 7));
        destroy_process(proc);
        free_bytecode(bytecode);
        destroy_code_builder(code);
        destroy_data_builder(data);
        destroy_arena(arena);
    }
    return true;
}

bool test_try_catch_returns(void) {
    arena_t *arena = create_arena(8);
    for (int throws = 0; throws < 2; ++throws) {
        expression_t *value = (expression_t *)create_integer_node(arena, 7);
        node_t *body = throws ? create_throw_node(arena, value) : create_return_node(arena, value);
        node_t *ret = create_return_node(arena, (expression_t *)create_integer_node(arena, 8));
        node_t *node = create_try_catch_node(arena,
                                             (statement_t *)body,
                                             (string_view_t){U"e", 1},
                                             block(arena, ret));
        abstract_state_t *state = create_abstract_state(arena);
        const lattice_element_t *returned = NULL;
        state->return_value = &returned;
        ASSERT(execute_node(node, state, arena) == state);
        ASSERT(state->control_flow == FLOW_RETURN && !state->handler);
        ASSERT(returned && returned->type == LATTICE_INTEGER_CONSTANT);
        ASSERT(((const integer_constant_element_t *)returned)->value == (throws ? 8 : 7));
        execute_node(node, state, arena);
        ASSERT(state->control_flow == FLOW_RETURN);
        destroy_abstract_state(state);
    }
    destroy_arena(arena);
    return true;
}
