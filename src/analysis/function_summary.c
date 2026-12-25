/** @file function_summary.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Function summary lifetime and diagnostic rendering.
 */
#include "function_summary.h"

#include "c_contract.h"
#include "c_expression.h"
#include "c_storage.h"
#include "graph/declarations.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "native_ownership.h"

#include <assert.h>
#include <string.h>

function_summary_t *
create_function_summary(arena_t *arena, const node_t *function, size_t parameter_count) {
    assert(arena && function);
    function_summary_t *summary = alloc_zeroed_from_arena(arena, sizeof(*summary));
    summary->function = function;
    summary->parameter_count = parameter_count;
    if (parameter_count)
        summary->parameter_types =
            alloc_from_arena(arena, parameter_count * sizeof(*summary->parameter_types));
    for (size_t i = 0; i < parameter_count; i++)
        summary->parameter_types[i] = make_top_element();
    reset_function_summary(summary);
    return summary;
}

void reset_function_summary(function_summary_t *summary) {
    summary->return_type = make_top_element();
    summary->effects = FUNCTION_EFFECT_UNKNOWN;
    summary->direct_effects = FUNCTION_EFFECT_UNKNOWN;
    summary->field_writes = NULL;
    summary->field_write_count = 0;
    summary->has_calls = false;
    summary->effect_calls = NULL;
    summary->effect_targets = NULL;
    summary->captures = NULL;
    summary->status = FUNCTION_UNANALYZED;
    summary->c_support = FUNCTION_C_UNKNOWN;
    summary->c_blockers = C_BLOCKER_ANALYSIS;
    summary->operator_proofs_complete = false;
    summary->c_expressions = NULL;
    summary->c_local_allocation_sites = 0;
    summary->c_local_repeated_allocation = false;
    summary->c_cycle_budget_report = false;
    summary->c_cycle_budget_known = false;
    summary->c_cycle_budget = 0;
    summary->c_local_cycles = (native_cycle_evidence_t){0};
    summary->c_ownership = NULL;
    summary->c_ownership_inconclusive = false;
    summary->c_storage = NULL;
    summary->c_calls = NULL;
    summary->iterations = 0;
}

const function_summary_t *snapshot_function_summary(arena_t *arena,
                                                    const function_summary_t *summary) {
    function_summary_t *copy =
        create_function_summary(arena, summary->function, summary->parameter_count);
    const lattice_element_t **parameters = copy->parameter_types;
    *copy = *summary;
    copy->next = NULL;
    copy->parameter_types = parameters;
    if (summary->parameter_count)
        memcpy(parameters,
               summary->parameter_types,
               summary->parameter_count * sizeof(*parameters));
    if (summary->field_write_count) {
        size_t bytes = summary->field_write_count * sizeof(*summary->field_writes);
        parameter_field_write_t *writes = alloc_from_arena(arena, bytes);
        memcpy(writes, summary->field_writes, bytes);
        copy->field_writes = writes;
    }
    function_capture_t **tail = &copy->captures;
    for (const function_capture_t *capture = summary->captures; capture; capture = capture->next) {
        *tail = alloc_from_arena(arena, sizeof(**tail));
        **tail = *capture;
        tail = &(*tail)->next;
    }
    *tail = NULL;
    function_effect_call_t **call_tail = &copy->effect_calls;
    for (const function_effect_call_t *call = summary->effect_calls; call; call = call->next) {
        *call_tail = alloc_from_arena(arena, sizeof(**call_tail));
        **call_tail = *call;
        call_tail = &(*call_tail)->next;
    }
    *call_tail = NULL;
    native_ownership_event_t *ownership = NULL, **ownership_tail = &ownership;
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next) {
        *ownership_tail = alloc_from_arena(arena, sizeof(**ownership_tail));
        **ownership_tail = *event;
        ownership_tail = &(*ownership_tail)->next;
    }
    *ownership_tail = NULL;
    copy->c_ownership = ownership;
    c_expression_proof_t **proof_tail = &copy->c_expressions;
    for (const c_expression_proof_t *proof = summary->c_expressions; proof; proof = proof->next) {
        *proof_tail = alloc_from_arena(arena, sizeof(**proof_tail));
        **proof_tail = *proof;
        proof_tail = &(*proof_tail)->next;
    }
    *proof_tail = NULL;
    c_call_t **target_tail = &copy->effect_targets;
    for (const c_call_t *call = summary->effect_targets; call; call = call->next) {
        *target_tail = alloc_from_arena(arena, sizeof(**target_tail));
        **target_tail = *call;
        target_tail = &(*target_tail)->next;
    }
    *target_tail = NULL;
    c_call_t **c_tail = &copy->c_calls;
    for (const c_call_t *call = summary->c_calls; call; call = call->next) {
        *c_tail = alloc_from_arena(arena, sizeof(**c_tail));
        **c_tail = *call;
        c_tail = &(*c_tail)->next;
    }
    *c_tail = NULL;
    return copy;
}

static void append_effects(string_builder_t *builder, uint32_t effects) {
    if (!effects)
        append_static_string(builder, U"none");
    else {
        bool separator = false;

        static const struct {
            const gchar_t *name;
            uint32_t flag;
        } entries[] = {
            {U"input", FUNCTION_EFFECT_INPUT},
            {U"output", FUNCTION_EFFECT_OUTPUT},
            {U"external-read", FUNCTION_EFFECT_EXTERNAL_READ},
            {U"external-write", FUNCTION_EFFECT_EXTERNAL_WRITE},
            {U"unknown", FUNCTION_EFFECT_UNKNOWN},
        };

        for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); i++) {
            if (effects & entries[i].flag) {
                if (separator)
                    append_char(builder, U'|');
                append_string(builder, entries[i].name);
                separator = true;
            }
        }
    }
}

string_value_t function_summary_to_string(const function_summary_t *summary) {
    const gchar_t *status = summary->status == FUNCTION_UNANALYZED  ? U"unanalyzed"
                            : summary->status == FUNCTION_ANALYZING ? U"analyzing"
                            : summary->status == FUNCTION_ANALYZED  ? U"analyzed"
                                                                    : U"inconclusive";
    const gchar_t *support = summary->c_support == FUNCTION_C_SUPPORTED     ? U"supported"
                             : summary->c_support == FUNCTION_C_UNSUPPORTED ? U"unsupported"
                                                                            : U"unknown";
    string_builder_t builder;
    init_string_builder(&builder, 0);
    append_string(&builder, status);
    append_char(&builder, U' ');
    string_value_t signature = function_signature_to_string(summary);
    append_string_value(&builder, signature);
    FREE_STRING(signature);
    append_static_string(&builder, U" -> ");
    string_value_t result = lattice_to_string(summary->return_type);
    append_string_value(&builder, result);
    FREE_STRING(result);
    append_static_string(&builder, U" effects=");
    append_effects(&builder, summary->effects);
    append_static_string(&builder, U" c=");
    append_string(&builder, support);
    if (summary->iterations) {
        string_value_t suffix = format_string(U" iterations=%zu", summary->iterations);
        append_string_value(&builder, suffix);
        FREE_STRING(suffix);
    }
    append_string(&builder,
                  function_summary_is_pure(summary) ? U" purity=pure" : U" purity=unknown");
    append_static_string(&builder, U" direct-effects=");
    append_effects(&builder, summary->direct_effects);
    append_string(&builder,
                  summary->has_calls ? U" calls=yes captures=[" : U" calls=no captures=[");
    for (const function_capture_t *capture = summary->captures; capture; capture = capture->next) {
        if (capture != summary->captures)
            append_char(&builder, U',');
        append_string_value(&builder, VIEW_TO_VALUE(capture->name));
        const node_t *declaration = &capture->declarator->base;
        while (declaration && (!declaration->position || !declaration->position->begin))
            declaration = declaration->parent;
        const full_position_t *position = declaration ? declaration->position->begin : NULL;
        string_value_t location = format_string(U"@%zu.%zu:",
                                                position ? position->row : 0,
                                                position ? position->column : 0);
        append_string_value(&builder, location);
        FREE_STRING(location);
        if (capture->access & FUNCTION_CAPTURE_READ)
            append_static_string(&builder, U"read");
        if (capture->access == (FUNCTION_CAPTURE_READ | FUNCTION_CAPTURE_WRITE))
            append_char(&builder, U'|');
        if (capture->access & FUNCTION_CAPTURE_WRITE)
            append_static_string(&builder, U"write");
    }
    append_static_string(&builder, U"] c-blockers=");
    string_value_t blockers = c_blockers_to_string(summary->c_blockers);
    string_value_t text = append_string_value(&builder, blockers);
    FREE_STRING(blockers);
    bool any_storage = false;
    for (const c_storage_binding_t *entry = summary->c_storage; entry; entry = entry->next) {
        if (entry->parameter || entry->invalid || !c_is_nullable(entry->type))
            continue;
        append_string(&builder, any_storage ? U"," : U" c-storage=[");
        any_storage = true;
        const node_t *declaration = &entry->declaration->base;
        while (declaration && (!declaration->position || !declaration->position->begin))
            declaration = declaration->parent;
        const full_position_t *position = declaration ? declaration->position->begin : NULL;
        append_string_view(&builder, entry->declaration->name);
        string_value_t item = format_string(U"@%zu.%zu:%s",
                                            position ? position->row : 0,
                                            position ? position->column : 0,
                                            c_expression_type_name(entry->type));
        text = append_string_value(&builder, item);
        FREE_STRING(item);
    }
    if (any_storage)
        text = append_char(&builder, U']');
    bool any_ownership = false;
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next) {
        append_string(&builder, any_ownership ? U"," : U" c-ownership=[");
        any_ownership = true;
        if (event->retained.kind == NATIVE_OWNERSHIP_SLOT_ELEMENT) {
            const gchar_t *prefix =
                event->slot_access ? (event->write ? U"slot-write" : U"slot-read") : U"retain";
            string_value_t slot = format_string(U"%s:element:%zu", prefix, event->retained.index);
            append_string_value(&builder, slot);
            FREE_STRING(slot);
        } else if (event->retained.kind == NATIVE_OWNERSHIP_SLOT_FIELD) {
            append_string(&builder,
                          event->slot_access
                              ? (event->write ? U"slot-write:field:" : U"slot-read:field:")
                              : U"retain:field:");
            append_string_view(&builder, event->retained.field->name);
        } else if (event->declaration) {
            append_string(&builder, event->write ? U"write:" : U"read:");
            append_string_view(&builder, event->declaration->name);
        } else {
            append_string(&builder, U"expr");
        }
        const node_t *node = event->node;
        while (node && (!node->position || !node->position->begin))
            node = node->parent;
        const full_position_t *position = node ? node->position->begin : NULL;
        string_value_t item = format_string(U"@%zu.%zu:%s/%s",
                                            position ? position->row : 0,
                                            position ? position->column : 0,
                                            native_ownership_kind_name(event->fact.kind),
                                            native_ownership_origin_name(event->fact.origin));
        text = append_string_value(&builder, item);
        FREE_STRING(item);
        if (event->retained.kind) {
            const node_t *source = event->allocation_site;
            while (source && (!source->position || !source->position->begin))
                source = source->parent;
            const full_position_t *allocation = source ? source->position->begin : NULL;
            if (allocation) {
                string_value_t location =
                    format_string(U":source@%zu.%zu", allocation->row, allocation->column);
                text = append_string_value(&builder, location);
                FREE_STRING(location);
            } else
                text = append_static_string(&builder, U":source=unknown");
            if (event->slot_access) {
                source = event->receiver_site;
                while (source && (!source->position || !source->position->begin))
                    source = source->parent;
                allocation = source ? source->position->begin : NULL;
                if (allocation) {
                    string_value_t location =
                        format_string(U":receiver@%zu.%zu", allocation->row, allocation->column);
                    text = append_string_value(&builder, location);
                    FREE_STRING(location);
                } else
                    text = append_static_string(&builder, U":receiver=unknown");
            }
        }
    }
    if (summary->c_ownership_inconclusive)
        text = append_static_string(&builder, U" c-ownership=unknown");
    else if (any_ownership)
        text = append_char(&builder, U']');
    const native_cycle_evidence_t *cycles = &summary->c_local_cycles;
    if (cycles->observed) {
        string_value_t item = format_string(U" c-local-cycles=%s:cyclic=%zu:retained=%zu",
                                            cycles->unknown ? U"unknown" : U"observed",
                                            cycles->cyclic,
                                            cycles->retained);
        text = append_string_value(&builder, item);
        FREE_STRING(item);
    }
    if (summary->c_cycle_budget_report) {
        if (!summary->c_cycle_budget_known)
            text = append_static_string(&builder, U" c-cycle-symbolic=unknown");
        else {
            string_value_t item =
                format_string(U" c-cycle-symbolic=upper:%zu", summary->c_cycle_budget);
            text = append_string_value(&builder, item);
            FREE_STRING(item);
        }
    }
    return text;
}

function_summary_set_t *
create_function_summary_set(arena_t *arena, const node_t *function, size_t parameter_count) {
    function_summary_set_t *set = alloc_zeroed_from_arena(arena, sizeof(*set));
    set->arena = arena;
    set->function = function;
    set->parameter_count = parameter_count;
    return set;
}

void reset_function_summary_set(function_summary_set_t *set) {
    set->head = set->tail = NULL;
    set->local_scope_checked = false;
    set->local_scope_private = false;
    set->stores_analyzed = false;
    set->field_write_count = 0;
    set->field_writes = NULL;
}

/** @brief Removes value refinements and identities from a specialization key. */
const lattice_element_t *function_summary_type(const lattice_element_t *value) {
    switch (value->type) {
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER:
            return make_integer_element();
        case LATTICE_REAL_CONSTANT:
        case LATTICE_REAL:
            return make_real_element();
        case LATTICE_STRING_CONSTANT:
        case LATTICE_STRING:
            return make_string_element();
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_CHAR:
            return make_char_element();
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_BOOLEAN:
            return make_boolean_element();
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return make_function_element();
        case LATTICE_TYPED_ARRAY:
        case LATTICE_ARRAY:
            return make_array_element();
        case LATTICE_BOTTOM:
            return make_bottom_element();
        case LATTICE_NULL:
            return make_null_element();
        case LATTICE_NUMERIC:
            return make_numeric_element();
        case LATTICE_NULLABLE:
            return canonical_nullable_scalar(
                function_summary_type(((const nullable_element_t *)value)->non_null)->type);
        case LATTICE_NOT_NULL:
            return make_not_null_element();
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_user_defined_object_element();
        default:
            return make_top_element();
    }
}

bool function_summary_type_covers(const lattice_element_t *domain, const lattice_element_t *value) {
    if (domain == value || domain->type == LATTICE_TOP || value->type == LATTICE_BOTTOM)
        return true;
    if (domain->type == LATTICE_NULLABLE) {
        if (value->type == LATTICE_NULL)
            return true;
        const lattice_element_t *part = ((const nullable_element_t *)domain)->non_null;
        if (value->type == LATTICE_NULLABLE)
            value = ((const nullable_element_t *)value)->non_null;
        return function_summary_type_covers(part, value);
    }
    if (domain->type == LATTICE_NOT_NULL)
        return value->type != LATTICE_TOP && value->type != LATTICE_NULL
               && value->type != LATTICE_NULLABLE;
    return domain->type == LATTICE_NUMERIC
           && (value->type == LATTICE_INTEGER || value->type == LATTICE_REAL);
}

/** @brief Whether a registered signature covers all normalized actual arguments. */
static bool signature_applies(const function_summary_t *summary,
                              const lattice_element_t *const *args,
                              size_t count,
                              bool *exact) {
    *exact = true;
    for (size_t i = 0; i < summary->parameter_count; ++i) {
        const lattice_element_t *value =
            function_summary_type(i < count ? args[i] : make_null_element());
        const lattice_element_t *domain = summary->parameter_types[i];
        *exact &= domain == value;
        if (!function_summary_type_covers(domain, value))
            return false;
    }
    return true;
}

/** @brief Whether every parameter domain of the narrower signature fits the broader one. */
static bool signature_covers(const function_summary_t *broader,
                             const function_summary_t *narrower) {
    for (size_t i = 0; i < broader->parameter_count; ++i)
        if (!function_summary_type_covers(broader->parameter_types[i],
                                          narrower->parameter_types[i]))
            return false;
    return true;
}

/** @brief Prefer an exact key, otherwise require a unique most specific covering signature.
 * Nullable domains can overlap at null without either covering the other.
 */
function_summary_t *find_function_specialization(function_summary_set_t *set,
                                                 const lattice_element_t *const *args,
                                                 size_t count,
                                                 bool *matched_exactly) {
    *matched_exactly = false;
    function_summary_t *fallback = NULL;
    for (function_summary_t *s = set->head; s; s = s->next) {
        bool exact;
        if (!signature_applies(s, args, count, &exact))
            continue;
        if (exact) {
            *matched_exactly = true;
            return s;
        }
        if (!fallback || signature_covers(fallback, s))
            fallback = s;
    }
    if (fallback) {
        /* A later narrower candidate may dominate earlier incomparable domains.
           Refuse inference if any applicable domain does not cover the winner. */
        for (function_summary_t *s = set->head; s; s = s->next) {
            bool exact;
            if (s != fallback && signature_applies(s, args, count, &exact)
                && !signature_covers(s, fallback))
                return NULL;
        }
    }
    return fallback;
}

function_summary_t *register_function_specialization(function_summary_set_t *set,
                                                     const lattice_element_t *const *args,
                                                     size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (args[i]->type == LATTICE_BOTTOM)
            return NULL;
    }
    for (function_summary_t *summary = set->head; summary; summary = summary->next) {
        size_t i = 0;
        while (i < set->parameter_count
               && summary->parameter_types[i]
                      == function_summary_type(i < count ? args[i] : make_null_element()))
            i++;
        if (i == set->parameter_count)
            return summary;
    }
    function_summary_t *summary =
        create_function_summary(set->arena, set->function, set->parameter_count);
    for (size_t i = 0; i < set->parameter_count; i++)
        summary->parameter_types[i] =
            function_summary_type(i < count ? args[i] : make_null_element());
    if (set->tail)
        set->tail->next = summary;
    else
        set->head = summary;
    set->tail = summary;
    return summary;
}

string_value_t function_signature_to_string(const function_summary_t *summary) {
    string_builder_t builder;
    init_string_builder(&builder, 0);
    append_char(&builder, U'(');
    for (size_t i = 0; i < summary->parameter_count; i++) {
        if (i)
            append_static_string(&builder, U", ");
        string_value_t type = lattice_to_string(summary->parameter_types[i]);
        append_string_value(&builder, type);
        FREE_STRING(type);
    }
    return append_char(&builder, U')');
}

bool function_summary_is_pure(const function_summary_t *summary) {
    return summary->effects == FUNCTION_EFFECT_NONE;
}

uint32_t function_summary_flags(const function_summary_set_t *set) {
    uint32_t flags = set->head ? NODE_FLAG_PURE | NODE_FLAG_C_COMPATIBLE : 0;
    for (const function_summary_t *s = set->head; s; s = s->next) {
        if (!function_summary_is_pure(s))
            flags &= ~NODE_FLAG_PURE;
        if (s->c_support != FUNCTION_C_SUPPORTED)
            flags &= ~NODE_FLAG_C_COMPATIBLE;
    }
    return flags;
}

const function_summary_t *select_function_c_view(const function_summary_set_t *set) {
    for (const function_summary_t *s = set->head; s; s = s->next) {
        if (s->c_support == FUNCTION_C_SUPPORTED)
            return s;
    }
    return NULL;
}
