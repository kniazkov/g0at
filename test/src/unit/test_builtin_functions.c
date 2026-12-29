/** @file test_builtin_functions.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Compare native abstract executors with runtime calls.
 */
#include "test_builtin_functions.h"

#include "analysis/function_call.h"
#include "analysis/lattice.h"
#include "builtins/registry.h"
#include "graph/declarations.h"
#include "lib/memory/allocate.h"
#include "model/context.h"
#include "model/process.h"
#include "model/thread.h"
#include "test_macro.h"

#include <math.h>
#include <stdio.h>

static const builtin_function_t *lookup(const gchar_t *name) {
    return find_builtin_function((string_view_t){name, STRLEN(name)});
}

bool test_builtin_registry() {
    size_t count;
    const builtin_function_t *const *functions = get_builtin_functions(&count);
    ASSERT(count == 59 && count == BUILTIN_FUNCTION_COUNT);
    ASSERT(get_object_keys(get_root_context()->data).size == count + 2 + 16);
    for (size_t i = 0; i < count; i++) {
        const builtin_function_t *f = functions[i];
        ASSERT(f && f->execute && f->interpret && f->get_object && f->name);
        ASSERT(lookup(f->name) == f);
        process_t *proc = create_process();
        object_t *key =
            create_string_object(proc, (string_value_t){f->name, STRLEN(f->name), false});
        ASSERT(get_object_property(get_root_context()->data, key) == f->get_object());
        DECREF(key);
        destroy_process(proc);
        ASSERT(f->effects
               == ((!STRCMP(f->name, U"print") || !STRCMP(f->name, U"println"))
                       ? BUILTIN_EFFECT_OUTPUT
                   : (!STRCMP(f->name, U"spawn") || !STRCMP(f->name, U"join"))
                       ? BUILTIN_EFFECT_BINDINGS
                   : f == &builtin_open ? BUILTIN_EFFECT_INPUT | BUILTIN_EFFECT_OUTPUT
                   : (f == &builtin_resource || f == &builtin_native) ? BUILTIN_EFFECT_INPUT
                   : !STRCMP(f->name, U"exit")                        ? BUILTIN_EFFECT_TERMINATION
                   : !STRCMP(f->name, U"input")                       ? BUILTIN_EFFECT_INPUT
                                                                      : BUILTIN_EFFECT_NONE));
    }
    /* Thread operations are not numeric functions. Their abstract domains and
       binding effects conservatively account for concurrently executed code. */
    ASSERT(lookup(U"callable") == &builtin_callable && builtin_callable.min_args == 1);
    ASSERT(builtin_callable.interpret(NULL, NULL, 1)->type == LATTICE_BOOLEAN);
    ASSERT(builtin_callable.interpret(NULL, NULL, 0)->type == LATTICE_BOTTOM);
    ASSERT(lookup(U"spawn") == &builtin_spawn && lookup(U"join") == &builtin_join);
    ASSERT(builtin_spawn.min_args == 1 && builtin_join.min_args == 0);
    ASSERT(builtin_spawn.interpret(NULL, NULL, 1)->type == LATTICE_INTEGER);
    ASSERT(builtin_join.interpret(NULL, NULL, 1)->type == LATTICE_TOP);
    process_t *inactive = create_process();
    ASSERT(lookup(U"native") == &builtin_native && builtin_native.min_args == 1);
    object_t *path = create_string_object(inactive, STATIC_STRING(U"absent.bin"));
    operation_result_t no_binding = builtin_native.execute(&path, 1, inactive->main_thread);
    ASSERT(no_binding.is_exception);
    string_value_t reason = convert_object_to_string(no_binding.value);
    ASSERT(!STRCMP(reason.data, U"Unknown local extension key"));
    FREE_STRING(reason);
    DECREF(no_binding.value);
    object_t *bad_native[] = {path, get_static_integer_object(1)};
    no_binding = builtin_native.execute(bad_native, 2, inactive->main_thread);
    ASSERT(no_binding.is_exception && no_binding.value == get_exception_invalid_argument());
    DECREF(no_binding.value);
    no_binding = builtin_native.execute(bad_native + 1, 1, inactive->main_thread);
    ASSERT(no_binding.is_exception && no_binding.value == get_exception_invalid_argument());
    DECREF(no_binding.value);
    operation_result_t unopened = builtin_open.execute(&path, 1, inactive->main_thread);
    ASSERT(unopened.is_exception && unopened.value == get_exception_invalid_operation());
    DECREF(unopened.value);
    DECREF(path);
    object_t *callable = get_function_sign();
    operation_result_t spawn_result = builtin_spawn.execute(&callable, 1, inactive->main_thread);
    ASSERT(spawn_result.is_exception && spawn_result.value == get_exception_invalid_operation());
    DECREF(spawn_result.value);
    /* An inactive raw call must neither schedule a worker nor inspect execution
       state. The invalid-operation preflight also precedes callable validation. */
    object_t *not_callable = get_static_integer_object(1);
    spawn_result = builtin_spawn.execute(&not_callable, 1, inactive->main_thread);
    ASSERT(spawn_result.is_exception && spawn_result.value == get_exception_invalid_operation());
    DECREF(spawn_result.value);
    process_execution_enter(inactive);
    spawn_result = builtin_spawn.execute(&callable, 1, inactive->main_thread);
    ASSERT(spawn_result.is_exception && spawn_result.value == get_exception_invalid_operation());
    DECREF(spawn_result.value);
    ASSERT(!inactive->execution && !inactive->active_threads
           && inactive->main_thread->next == inactive->main_thread);
    process_execution_leave(inactive);
    object_t *id = create_integer_object(inactive, 1);
    operation_result_t join_result = builtin_join.execute(&id, 1, inactive->main_thread);
    ASSERT(join_result.is_exception && join_result.value == get_exception_invalid_operation());
    DECREF(join_result.value);
    DECREF(id);
    destroy_process(inactive);
    ASSERT(!lookup(U"pi") && !lookup(U"Exceptions") && !lookup(U"sig") && !lookup(U"signx"));
    const gchar_t raw[] = {U's', U'i', U'g', U'n', U'x'};
    ASSERT(find_builtin_function((string_view_t){raw, 4}) == lookup(U"sign"));
    arena_t *arena = create_arena(8);
    const lattice_element_t *a = make_builtin_function_element(arena, lookup(U"sign"));
    const lattice_element_t *b = make_builtin_function_element(arena, lookup(U"sqrt"));
    const lattice_element_t *same = make_builtin_function_element(arena, lookup(U"sign"));
    ASSERT(lattice_join(arena, a, same) == a);
    ASSERT(lattice_join(arena, a, b)->type == LATTICE_FUNCTION);
    ASSERT(lattice_meet(arena, a, b)->type == LATTICE_BOTTOM);
    ASSERT(lattice_meet(arena, a, make_function_element()) == a);
    destroy_arena(arena);
    return true;
}

typedef struct {
    bool integer;
    int64_t i;
    double r;
} sample_t;

bool test_builtin_numeric_results() {
    sample_t samples[] = {{true, INT64_MIN},
                          {true, INT64_MAX},
                          {true, -4},
                          {true, 0},
                          {true, 9},
                          {false, 0, -0.0},
                          {false, 0, 0.25},
                          {false, 0, -2.0},
                          {false, 0, 0x1p63},
                          {false, 0, -1.5},
                          {false, 0, INFINITY},
                          {false, 0, -INFINITY},
                          {false, 0, NAN}};
    size_t total;
    const builtin_function_t *const *functions = get_builtin_functions(&total);
    for (size_t f = 0; f < total; f++) {
        const builtin_function_t *descriptor = functions[f];
        if (descriptor == &builtin_open || descriptor == &builtin_resource
            || descriptor == &builtin_native || descriptor == &builtin_print
            || descriptor == &builtin_println || descriptor == &builtin_input
            || descriptor == &builtin_exit || descriptor == &builtin_spawn
            || descriptor == &builtin_join || descriptor == &builtin_int
            || descriptor == &builtin_ord || descriptor == &builtin_chr
            || descriptor == &builtin_trim || descriptor == &builtin_instance_of
            || descriptor == &builtin_char_at || descriptor == &builtin_substring
            || descriptor == &builtin_contains || descriptor == &builtin_index_of
            || descriptor == &builtin_last_index_of || descriptor == &builtin_starts_with
            || descriptor == &builtin_ends_with || descriptor == &builtin_is_empty
            || descriptor == &builtin_is_blank || descriptor == &builtin_to_upper_case
            || descriptor == &builtin_to_lower_case || descriptor == &builtin_replace
            || descriptor == &builtin_repeat || descriptor == &builtin_format
            || descriptor == &builtin_str || descriptor == &builtin_callable)
            continue;
        for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++) {
            for (size_t j = 0;
                 j < (descriptor->min_args == 2 ? sizeof(samples) / sizeof(*samples) : 1);
                 j++) {
                arena_t *arena = create_arena(8);
                abstract_state_t *state = create_abstract_state(arena);
                process_t *proc = create_process();
                sample_t selected[] = {samples[i], samples[j]};
                const lattice_element_t *args[2];
                object_t *objects[2];
                for (size_t k = 0; k < descriptor->min_args; k++) {
                    args[k] = selected[k].integer
                                  ? make_integer_constant_element(arena, selected[k].i)
                                  : make_real_constant_element(arena, selected[k].r);
                    objects[k] = selected[k].integer
                                     ? create_integer_object(proc, selected[k].i)
                                     : create_real_number_object(proc, selected[k].r);
                }
                for (size_t k = 0; k < descriptor->min_args; k++)
                    push_object_onto_stack(proc->main_thread->data_stack, objects[k]);
                const lattice_element_t *value =
                    interpret_function_call(make_builtin_function_element(arena, descriptor),
                                            args,
                                            descriptor->min_args,
                                            state);
                ASSERT(call_object(descriptor->get_object(),
                                   descriptor->min_args,
                                   NULL,
                                   proc->main_thread));
                ASSERT(!proc->main_thread->exception.value
                       && proc->main_thread->data_stack->size == 1);
                object_t *actual = pop_object_from_stack(proc->main_thread->data_stack);
                if (descriptor == &builtin_sign
                    || (descriptor == &builtin_abs && selected[0].integer)) {
                    ASSERT(is_integer_object(actual));
                    ASSERT(value->type == LATTICE_INTEGER_CONSTANT);
                    ASSERT(get_object_integer_value(actual).value
                           == ((const integer_constant_element_t *)value)->value);
                } else {
                    ASSERT(!is_integer_object(actual));
                    ASSERT(value->type == LATTICE_REAL_CONSTANT);
                    double expected = ((const real_constant_element_t *)value)->value;
                    double number = get_object_real_value(actual).value;
                    ASSERT((isnan(expected) && isnan(number)) || expected == number);
                    if (expected == 0) {
                        ASSERT(!!signbit(expected) == !!signbit(number));
                    }
                }
                DECREF(actual);
                destroy_process(proc);
                destroy_abstract_state(state);
                destroy_arena(arena);
            }
        }
    }
    return true;
}

bool test_builtin_errors() {
    size_t count;
    const builtin_function_t *const *functions = get_builtin_functions(&count);
    for (size_t i = 0; i < count; i++) {
        for (size_t supplied = 0; supplied < functions[i]->min_args; supplied++) {
            process_t *proc = create_process();
            arena_t *arena = create_arena(8);
            abstract_state_t *state = create_abstract_state(arena);
            const lattice_element_t *args[] = {make_integer_constant_element(arena, 1)};
            if (supplied)
                push_object_onto_stack(proc->main_thread->data_stack,
                                       create_integer_object(proc, 1));
            ASSERT(!call_object(functions[i]->get_object(), supplied, NULL, proc->main_thread));
            ASSERT(proc->main_thread->exception.value == get_exception_invalid_argument());
            ASSERT(proc->main_thread->data_stack->size == 0);
            ASSERT(interpret_function_call(make_builtin_function_element(arena, functions[i]),
                                           args,
                                           supplied,
                                           state)
                       ->type
                   == LATTICE_BOTTOM);
            ASSERT(state->control_flow == FLOW_UNREACHABLE);
            destroy_abstract_state(state);
            destroy_arena(arena);
            destroy_process(proc);
        }
    }
    for (size_t i = 0; i < count; i++) {
        const builtin_function_t *f = functions[i];
        if (f == &builtin_open || f == &builtin_resource || f == &builtin_native
            || f == &builtin_print || f == &builtin_println || f == &builtin_input
            || f == &builtin_int || f == &builtin_str || f == &builtin_spawn || f == &builtin_join
            || f == &builtin_callable)
            continue;
        for (size_t bad = 0; bad < f->min_args; bad++) {
            for (int kind = 0; kind < 5; kind++) {
                process_t *proc = create_process();
                object_t *root = get_root_object();
                object_t *wrong =
                    kind == 0   ? get_null_object()
                    : kind == 1 ? get_boolean_object(true)
                    : kind == 2 ? create_string_object(proc, (string_value_t){U"4", 1, false})
                    : kind == 3 ? get_function_sign()
                                : create_user_defined_object(proc, (object_array_t){&root, 1});
                for (size_t k = 0; k < f->min_args; k++)
                    push_object_onto_stack(proc->main_thread->data_stack,
                                           k == bad ? wrong : create_integer_object(proc, 1));
                ASSERT(!call_object(f->get_object(), f->min_args, NULL, proc->main_thread));
                ASSERT(proc->main_thread->exception.value == get_exception_invalid_argument());
                ASSERT(proc->main_thread->data_stack->size == 0);
                destroy_process(proc);
            }
        }
    }
    return true;
}

bool test_builtin_domains() {
    arena_t *arena = create_arena(8);
    abstract_state_t *state = create_abstract_state(arena);
    const lattice_element_t *sign = make_builtin_function_element(arena, lookup(U"sign"));
    const lattice_element_t *sqrt_value = make_builtin_function_element(arena, lookup(U"sqrt"));
    const lattice_element_t *args[] = {make_integer_range_element(arena, -9, -1),
                                       make_top_element()};
    const lattice_element_t *value = interpret_function_call(sign, args, 1, state);
    ASSERT(value->type == LATTICE_INTEGER_CONSTANT
           && ((const integer_constant_element_t *)value)->value == -1);
    args[0] = make_integer_range_element(arena, 0, 7);
    value = interpret_function_call(sign, args, 1, state);
    ASSERT(value->type == LATTICE_INTEGER_RANGE);
    ASSERT(((const integer_range_element_t *)value)->min == 0
           && ((const integer_range_element_t *)value)->max == 1);
    args[0] = make_top_element();
    ASSERT(interpret_function_call(sqrt_value, args, 1, state)->type == LATTICE_REAL);
    ASSERT(interpret_function_call(make_builtin_function_element(arena, lookup(U"atan")),
                                   args,
                                   2,
                                   state)
               ->type
           == LATTICE_REAL);
    args[0] = make_nullable_element(arena, make_integer_constant_element(arena, 7));
    ASSERT(interpret_function_call(sqrt_value, args, 1, state)->type == LATTICE_REAL);
    ASSERT(interpret_function_call(sign, args, 1, state)->type == LATTICE_INTEGER_RANGE);
    ASSERT(builtin_int.interpret(state, args, 1)->type == LATTICE_INTEGER);
    ASSERT(state->control_flow == FLOW_NORMAL);
    ASSERT(!state->builtin_bindings_unknown);
    declarator_t sentinel = {.name = {U"sentinel", 8}};
    const lattice_element_t *saved = make_integer_constant_element(arena, 17);
    set_in_abstract_state(state, &sentinel, saved);
    const builtin_function_t *printer = lookup(U"print");
    ASSERT(
        interpret_function_call(make_builtin_function_element(arena, printer), args, 1, state)->type
        == LATTICE_NULL);
    ASSERT(get_from_abstract_state(state, &sentinel) == saved);
    ASSERT(interpret_function_call(make_builtin_function_element(arena, lookup(U"println")),
                                   args,
                                   1,
                                   state)
               ->type
           == LATTICE_NULL);
    ASSERT(get_from_abstract_state(state, &sentinel) == saved);
    ASSERT(!state->builtin_bindings_unknown);
    builtin_function_t mutating = *printer;
    mutating.effects = BUILTIN_EFFECT_BINDINGS;
    ASSERT(interpret_function_call(make_builtin_function_element(arena, &mutating), args, 1, state)
               ->type
           == LATTICE_NULL);
    ASSERT(get_from_abstract_state(state, &sentinel)->type == LATTICE_TOP);
    ASSERT(state->builtin_bindings_unknown);
    set_in_abstract_state(state, &sentinel, saved);
    ASSERT(interpret_function_call(make_nullable_element(arena, sign), args, 1, state)->type
           == LATTICE_TOP);
    ASSERT(get_from_abstract_state(state, &sentinel)->type == LATTICE_TOP);
    ASSERT(state->control_flow == FLOW_NORMAL);
    args[0] = make_string_element();
    ASSERT(interpret_function_call(sign, args, 1, state)->type == LATTICE_BOTTOM);
    ASSERT(state->control_flow == FLOW_UNREACHABLE);
    destroy_abstract_state(state);
    destroy_arena(arena);
    return true;
}

bool test_string_builtin_char_arguments() {
    arena_t *arena = create_arena(8);
    abstract_state_t *state = create_abstract_state(arena);
    const lattice_element_t *str =
        make_string_constant_element(arena, (string_view_t){U"hello", 5});
    const lattice_element_t *ch = make_char_constant_element(arena, U'l');
    const lattice_element_t *ch_b = make_char_constant_element(arena, U'b');
    const lattice_element_t *args[3];
    const lattice_element_t *value;

    args[0] = str;
    args[1] = ch;
    value = builtin_index_of.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)value)->value == 2);
    value = builtin_last_index_of.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)value)->value == 3);
    value = builtin_starts_with.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_FALSE);
    value = builtin_ends_with.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_FALSE);

    args[1] = make_char_constant_element(arena, U'h');
    value = builtin_starts_with.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_TRUE);

    args[1] = make_char_constant_element(arena, U'o');
    value = builtin_ends_with.interpret(state, args, 2);
    ASSERT(value->type == LATTICE_TRUE);

    args[1] = make_char_constant_element(arena, U'l');
    args[2] = ch_b;
    value = builtin_replace.interpret(state, args, 3);
    ASSERT(value->type == LATTICE_STRING_CONSTANT);
    string_view_t replaced = ((const string_constant_element_t *)value)->value;
    ASSERT(replaced.length == 5);
    ASSERT(!MEMCMP(replaced.data, U"hebbo", 5));

    args[2] = make_char_constant_element(arena, U'x');
    value = builtin_replace.interpret(state, args, 3);
    ASSERT(value->type == LATTICE_STRING_CONSTANT);
    replaced = ((const string_constant_element_t *)value)->value;
    ASSERT(replaced.length == 5);
    ASSERT(!MEMCMP(replaced.data, U"hexxo", 5));

    destroy_abstract_state(state);
    destroy_arena(arena);
    return true;
}

bool test_abs_domains() {
    arena_t *arena = create_arena(8);
    abstract_state_t *state = create_abstract_state(arena);
    const lattice_element_t *args[] = {NULL};
    const lattice_element_t *domains[] = {make_integer_element(),
                                          make_integer_range_element(arena, -9, 4),
                                          make_real_element(),
                                          make_numeric_element(),
                                          make_top_element(),
                                          make_not_null_element(),
                                          make_true_element(),
                                          make_string_element(),
                                          make_null_element(),
                                          make_bottom_element()};
    const lattice_type_t expected[] = {LATTICE_INTEGER,
                                       LATTICE_INTEGER,
                                       LATTICE_REAL,
                                       LATTICE_NUMERIC,
                                       LATTICE_NUMERIC,
                                       LATTICE_NUMERIC,
                                       LATTICE_BOTTOM,
                                       LATTICE_BOTTOM,
                                       LATTICE_BOTTOM,
                                       LATTICE_BOTTOM};
    for (size_t i = 0; i < sizeof(domains) / sizeof(*domains); i++) {
        args[0] = domains[i];
        ASSERT(builtin_abs.interpret(state, args, 1)->type == expected[i]);
    }
    const int64_t inputs[] = {INT64_MIN, INT64_MAX, -9007199254740993LL, -7, 0, 7};
    const int64_t results[] = {INT64_MAX, INT64_MAX, 9007199254740993LL, 7, 0, 7};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); i++) {
        args[0] = make_integer_constant_element(arena, inputs[i]);
        const lattice_element_t *value = builtin_abs.interpret(state, args, 1);
        ASSERT(value->type == LATTICE_INTEGER_CONSTANT);
        ASSERT(((const integer_constant_element_t *)value)->value == results[i]);
    }
    destroy_abstract_state(state);
    destroy_arena(arena);
    return true;
}
