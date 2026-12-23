/** @file c_module.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stable C names and conservative closure over generic call proofs.
 */
#include "c_module.h"

#include "graph/replacement.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"

#include <string.h>

/** @brief Slot witness set for a guard, not a new wire representation. */
static unsigned slot_mask(c_value_type_t type) {
    c_value_type_t payload = c_nullable_payload(type);
    if (payload != C_VALUE_UNKNOWN)
        return (1u << C_VALUE_NULL) | slot_mask(payload);
    if (type == C_VALUE_NUMERIC)
        return (1u << C_VALUE_INT64) | (1u << C_VALUE_DOUBLE);
    return c_has_payload(type) ? 1u << type : 0;
}

bool c_module_signatures_overlap(const function_summary_t *a, const function_summary_t *b) {
    if (a->function != b->function || a->parameter_count != b->parameter_count)
        return false;
    for (size_t i = 0; i < a->parameter_count; ++i)
        if (!(slot_mask(classify_c_parameter(a->parameter_types[i]))
              & slot_mask(classify_c_parameter(b->parameter_types[i]))))
            return false;
    return true;
}

static bool eligible(const function_summary_t *summary) {
    if (summary->status != FUNCTION_ANALYZED || summary->c_support != FUNCTION_C_SUPPORTED
        || summary->c_blockers || (summary->effects & ~FUNCTION_EFFECT_OUTPUT))
        return false;
    c_generation_context_t context = {.summary = summary};
    return c_generation_signature_supported(&context);
}

/** @brief Lexicographic signature order, independent of observation order or addresses. */
static int compare_signature(const function_summary_t *a, const function_summary_t *b) {
    if (a->parameter_count != b->parameter_count)
        return a->parameter_count < b->parameter_count ? -1 : 1;
    for (size_t i = 0; i < a->parameter_count; i++) {
        lattice_type_t x = a->parameter_types[i]->type, y = b->parameter_types[i]->type;
        if (x != y)
            return x < y ? -1 : 1;
        if (x == LATTICE_NULLABLE) {
            c_value_type_t px = classify_c_parameter(a->parameter_types[i]);
            c_value_type_t py = classify_c_parameter(b->parameter_types[i]);
            if (px != py)
                return px < py ? -1 : 1;
        }
    }
    return 0;
}

const c_module_function_t *c_module_find(const c_module_t *module,
                                         const function_summary_t *summary) {
    if (!module || !summary)
        return NULL;
    for (const c_module_function_t *entry = module->head; entry; entry = entry->next) {
        if (entry->summary->function == summary->function
            && compare_signature(entry->summary, summary) == 0)
            return entry;
    }
    return NULL;
}

static string_view_t
make_name(arena_t *arena, size_t function_id, const function_summary_t *summary) {
    string_builder_t builder;
    init_string_builder(&builder, 32);
    string_value_t prefix = format_string(U"g_f%zu", function_id);
    append_string_value(&builder, prefix);
    FREE_STRING(prefix);
    for (size_t i = 0; i < summary->parameter_count; i++) {
        c_value_type_t type = classify_c_parameter(summary->parameter_types[i]);
        append_string(&builder,
                      type == C_VALUE_INT64              ? U"_i"
                      : type == C_VALUE_BOOL             ? U"_b"
                      : type == C_VALUE_CHAR             ? U"_c"
                      : type == C_VALUE_STRING           ? U"_s"
                      : type == C_VALUE_NUMERIC          ? U"_n"
                      : type == C_VALUE_NULLABLE_INT64   ? U"_ni"
                      : type == C_VALUE_NULLABLE_DOUBLE  ? U"_nr"
                      : type == C_VALUE_NULLABLE_NUMERIC ? U"_nn"
                      : type == C_VALUE_NULLABLE_BOOL    ? U"_nb"
                      : type == C_VALUE_NULLABLE_CHAR    ? U"_nc"
                      : type == C_VALUE_NULLABLE_STRING  ? U"_ns"
                                                         : U"_r");
    }
    string_value_t text = append_char(&builder, U'_');
    gchar_t *name = alloc_from_arena(arena, (text.length + 1) * sizeof(*name));
    memcpy(name, text.data, (text.length + 1) * sizeof(*name));
    string_view_t result = {name, text.length};
    FREE_STRING(text);
    return result;
}

static void
collect(c_module_t *module, arena_t *arena, const node_t *node, size_t *ordinal, bool stable_ids) {
    node = replacement_original(node);
    if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        size_t function_id = stable_ids ? node->bytecode_function_id : ++*ordinal;
        const function_summary_set_t *set = get_function_summaries(node);
        const function_summary_t *previous = NULL;
        for (;;) {
            const function_summary_t *best = NULL;
            for (const function_summary_t *s = set ? set->head : NULL; s; s = s->next) {
                if (eligible(s) && (!previous || compare_signature(s, previous) > 0)
                    && (!best || compare_signature(s, best) < 0))
                    best = s;
            }
            if (!best)
                break;
            c_module_function_t *entry = alloc_zeroed_from_arena(arena, sizeof(*entry));
            entry->id = module->count++;
            entry->function_id = function_id;
            entry->summary = best;
            entry->name = make_name(arena, function_id, best);
            entry->available = true;
            if (module->tail)
                module->tail->next = entry;
            else
                module->head = entry;
            module->tail = entry;
            previous = best;
        }
    }
    for (size_t i = 0; i < get_node_child_count(node); i++)
        collect(module, arena, get_node_child(node, i), ordinal, stable_ids);
}

static void dependencies(c_module_t *module, arena_t *arena, c_module_function_t *entry) {
    c_module_dependency_t **tail = &entry->dependencies;
    c_generation_callee_t *callee_tail = NULL;
    for (const c_call_t *call = entry->summary->c_calls; call; call = call->next) {
        const c_module_function_t *target = c_module_find(module, call->target);
        /* A snapshot must agree with the selected definition before binding. */
        if (target
            && (!c_same_result(target->summary->return_type, call->target->return_type)
                || target->summary->effects != call->target->effects
                || (target->summary->effects & ~entry->summary->effects)))
            target = NULL;
        bool duplicate = false;
        for (const c_module_dependency_t *old = entry->dependencies; old; old = old->next) {
            if (old->site == call->site) {
                duplicate = true;
                if (old->target != target)
                    entry->available = false;
            }
        }
        if (!target)
            entry->available = false;
        if (duplicate)
            continue;
        c_module_dependency_t *edge = alloc_zeroed_from_arena(arena, sizeof(*edge));
        edge->site = call->site;
        edge->target = target;
        *tail = edge;
        tail = &edge->next;
        if (!target)
            continue;
        bool known = false;
        for (const c_generation_callee_t *callee = entry->callees; callee; callee = callee->next)
            known |= callee->summary == target->summary;
        if (!known) {
            c_generation_callee_t *callee = alloc_zeroed_from_arena(arena, sizeof(*callee));
            callee->summary = target->summary;
            callee->name = target->name;
            callee->function_id = target->function_id;
            if (callee_tail)
                callee_tail->next = callee;
            else
                entry->callees = callee;
            callee_tail = callee;
        }
    }
}

static c_module_t *
create(arena_t *arena, const node_t *const *roots, size_t count, bool stable_ids) {
    c_module_t *module = alloc_zeroed_from_arena(arena, sizeof(*module));
    size_t ordinal = 0;
    for (size_t i = 0; i < count; ++i)
        if (roots[i])
            collect(module, arena, roots[i], &ordinal, stable_ids);
    for (c_module_function_t *entry = module->head; entry; entry = entry->next)
        dependencies(module, arena, entry);
    bool changed;
    do {
        changed = false;
        for (c_module_function_t *entry = module->head; entry; entry = entry->next) {
            if (!entry->available)
                continue;
            for (const c_module_dependency_t *edge = entry->dependencies; edge; edge = edge->next) {
                if (!edge->target || !edge->target->available) {
                    entry->available = false;
                    changed = true;
                    break;
                }
            }
        }
    } while (changed);
    for (const c_module_function_t *entry = module->head; entry; entry = entry->next)
        module->available_count += entry->available;
    return module;
}

c_module_t *create_c_module(arena_t *arena, const node_t *root) {
    return create(arena, &root, 1, false);
}

c_module_t *create_c_module_roots(arena_t *arena, const node_t *const *roots, size_t count) {
    return create(arena, roots, count, true);
}
