/** @file function_targets.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Set algebra and diagnostics for known call targets.
 */
#include "function_targets.h"

#include "graph/node.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

static size_t target_count(const lattice_element_t *value) {
    return value->type == LATTICE_KNOWN_FUNCTION ? 1 : ((const function_targets_t *)value)->count;
}

static const known_function_element_t *target_at(const lattice_element_t *value, size_t index) {
    return value->type == LATTICE_KNOWN_FUNCTION
               ? (const known_function_element_t *)value
               : ((const function_targets_t *)value)->items[index];
}

static bool same_target(const known_function_element_t *a, const known_function_element_t *b) {
    return a->node == b->node && a->owner == b->owner && a->builtin == b->builtin
           && a->imported == b->imported;
}

bool same_function_targets(const lattice_element_t *left, const lattice_element_t *right) {
    if (target_count(left) != target_count(right))
        return false;
    for (size_t i = 0; i < target_count(left); ++i)
        if (!same_target(target_at(left, i), target_at(right, i)))
            return false;
    return true;
}

static const full_position_t *location(const known_function_element_t *target) {
    return target->node->position ? target->node->position->begin : NULL;
}

/* Source order keeps diagnostics stable. Distinct activations of the same source
 * body retain separate entries without exposing process addresses in the output. */
static bool before(const known_function_element_t *a, const known_function_element_t *b) {
    const full_position_t *x = location(a);
    const full_position_t *y = location(b);
    if (!x || !y) {
        if (x != y)
            return x != NULL;
    } else {
        if (x->row != y->row)
            return x->row < y->row;
        if (x->column != y->column)
            return x->column < y->column;
    }
    if (a->node != b->node)
        return (uintptr_t)a->node < (uintptr_t)b->node;
    return (uintptr_t)a->owner < (uintptr_t)b->owner;
}

static const lattice_element_t *finish(arena_t *arena, const function_targets_t *set) {
    if (!set->count)
        return make_bottom_element();
    if (set->count == 1)
        return &set->items[0]->base;
    function_targets_t *result = alloc_from_arena(arena, sizeof(*result));
    *result = *set;
    return &result->base;
}

const lattice_element_t *join_function_targets(arena_t *arena,
                                               const lattice_element_t *left,
                                               const lattice_element_t *right) {
    if (same_function_targets(left, right))
        return left;
    /* Native descriptors and imported metadata have separate dispatch contracts. */
    if (!target_at(left, 0)->node || !target_at(right, 0)->node)
        return make_function_element();
    function_targets_t set = {.base = {LATTICE_FUNCTION_SET}};
    size_t i = 0, j = 0;
    while (i < target_count(left) || j < target_count(right)) {
        if (set.count == FUNCTION_TARGET_LIMIT)
            return make_function_element();
        const known_function_element_t *a = i < target_count(left) ? target_at(left, i) : NULL;
        const known_function_element_t *b = j < target_count(right) ? target_at(right, j) : NULL;
        if (a && b && same_target(a, b)) {
            set.items[set.count++] = a;
            ++i;
            ++j;
        } else if (!b || (a && before(a, b))) {
            set.items[set.count++] = a;
            ++i;
        } else {
            set.items[set.count++] = b;
            ++j;
        }
    }
    return finish(arena, &set);
}

const lattice_element_t *meet_function_targets(arena_t *arena,
                                               const lattice_element_t *left,
                                               const lattice_element_t *right) {
    function_targets_t set = {.base = {LATTICE_FUNCTION_SET}};
    for (size_t i = 0; i < target_count(left); ++i) {
        const known_function_element_t *target = target_at(left, i);
        for (size_t j = 0; j < target_count(right); ++j) {
            if (same_target(target, target_at(right, j))) {
                set.items[set.count++] = target;
                break;
            }
        }
    }
    return finish(arena, &set);
}

string_value_t describe_function_targets(const function_targets_t *targets) {
    string_builder_t builder = {0};
    append_static_string(&builder, U"function{");
    for (size_t i = 0; i < targets->count; ++i) {
        if (i)
            append_char(&builder, U',');
        const full_position_t *pos = location(targets->items[i]);
        if (pos) {
            string_value_t label = format_string(U"%zu.%zu", pos->row, pos->column);
            append_string_value(&builder, label);
            FREE_STRING(label);
        } else
            append_char(&builder, U'?');
    }
    return append_char(&builder, U'}');
}
