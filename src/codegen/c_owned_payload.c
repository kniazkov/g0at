/** @file c_owned_payload.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Transactional native lifetime emission for explicit C ownership layouts.
 */
#include "c_owned_payload.h"

#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

/** @brief Keep validation and expansion bounded even when nested layouts are reused. */
typedef struct {
    const c_owned_layout_t *path[32];
    size_t fields;
} layout_validation_t;

static bool valid_name(string_view_t name) {
    return name.length <= 128 && c_function_name_is_valid(name);
}

/** @brief Validate the entire plan before publishing any source. */
static c_generation_status_t validate(const c_owned_layout_t *layout,
                                      layout_validation_t *validation,
                                      size_t depth,
                                      bool *has_destroy) {
    if (!layout || !layout->proven)
        return C_GENERATION_NOT_PROVEN;
    if (depth >= sizeof(validation->path) / sizeof(*validation->path)
        || !valid_name(layout->type_name) || layout->field_count > 128
        || (layout->field_count && !layout->fields))
        return C_GENERATION_INVALID_REQUEST;
    for (size_t i = 0; i < depth; ++i)
        if (validation->path[i] == layout)
            return C_GENERATION_INVALID_REQUEST;
    validation->path[depth] = layout;
    for (size_t i = 0; i < layout->field_count; ++i) {
        const c_owned_field_t *field = layout->fields + i;
        if (++validation->fields > 1024 || !valid_name(field->name))
            return C_GENERATION_INVALID_REQUEST;
        for (size_t j = 0; j < i; ++j)
            if (string_view_equals(field->name, layout->fields[j].name))
                return C_GENERATION_INVALID_REQUEST;
        if (field->kind == C_OWNED_FIELD_UNKNOWN)
            return C_GENERATION_NOT_PROVEN;
        if (field->kind == C_OWNED_FIELD_INLINE || field->kind == C_OWNED_FIELD_EXCLUSIVE_PAYLOAD) {
            bool child_destroy = false;
            c_generation_status_t status =
                validate(field->nested, validation, depth + 1, &child_destroy);
            if (status != C_GENERATION_OK)
                return status;
            *has_destroy |= child_destroy || field->kind == C_OWNED_FIELD_EXCLUSIVE_PAYLOAD;
        } else {
            if (field->nested || field->kind < C_OWNED_FIELD_PLAIN
                || field->kind > C_OWNED_FIELD_EXCLUSIVE_STRING)
                return C_GENERATION_INVALID_REQUEST;
            *has_destroy |=
                field->kind != C_OWNED_FIELD_PLAIN && field->kind != C_OWNED_FIELD_BORROWED;
        }
    }
    return C_GENERATION_OK;
}

/** @brief Destroy owned members in deterministic reverse declaration order. */
static void emit_members(source_builder_t *builder,
                         size_t indent,
                         const c_owned_layout_t *layout,
                         string_view_t pointer) {
    for (size_t i = layout->field_count; i > 0; --i) {
        const c_owned_field_t *field = layout->fields + i - 1;
        if (field->kind == C_OWNED_FIELD_PLAIN || field->kind == C_OWNED_FIELD_BORROWED)
            continue;
        string_value_t member = format_string(U"(%v)->%v", pointer, field->name);
        switch (field->kind) {
            case C_OWNED_FIELD_SHARED_BLOCK:
                add_source(builder,
                           indent,
                           U"(void)goat_native_shared_release(g_context, %v);",
                           VALUE_TO_VIEW(member));
                break;
            case C_OWNED_FIELD_SHARED_STRING:
                /* An offset view never deallocates data; only the original owner is released. */
                add_source(builder,
                           indent,
                           U"(void)goat_native_shared_release(g_context, (%v).owner);",
                           VALUE_TO_VIEW(member));
                break;
            case C_OWNED_FIELD_NULLABLE_STRING:
                add_source(builder, indent, U"if ((%v).has_value)", VALUE_TO_VIEW(member));
                add_source(builder,
                           indent + 1,
                           U"(void)goat_native_shared_release(g_context, (%v).value.owner);",
                           VALUE_TO_VIEW(member));
                break;
            case C_OWNED_FIELD_EXCLUSIVE_BUFFER:
                add_source(builder, indent, U"if (%v)", VALUE_TO_VIEW(member));
                add_source(builder,
                           indent + 1,
                           U"goat_native_deallocate(g_context, %v);",
                           VALUE_TO_VIEW(member));
                break;
            case C_OWNED_FIELD_EXCLUSIVE_STRING:
                add_source(builder, indent, U"if ((%v).data)", VALUE_TO_VIEW(member));
                add_source(builder,
                           indent + 1,
                           U"goat_native_string_release(g_context, &(%v));",
                           VALUE_TO_VIEW(member));
                break;
            case C_OWNED_FIELD_INLINE: {
                string_value_t nested = format_string(U"&(%v)", VALUE_TO_VIEW(member));
                emit_members(builder, indent, field->nested, VALUE_TO_VIEW(nested));
                FREE_STRING(nested);
                break;
            }
            case C_OWNED_FIELD_EXCLUSIVE_PAYLOAD:
                add_source(builder, indent, U"if (%v) {", VALUE_TO_VIEW(member));
                emit_members(builder, indent + 1, field->nested, VALUE_TO_VIEW(member));
                add_source(builder,
                           indent + 1,
                           U"goat_native_deallocate(g_context, %v);",
                           VALUE_TO_VIEW(member));
                add_static_source(builder, indent, U"}");
                break;
            default:
                /* Validation excludes unknown fields or malformed layout descriptions. */
                break;
        }
        FREE_STRING(member);
    }
}

static void
emit_destroy(source_builder_t *builder, const c_owned_layout_t *layout, string_view_t prefix) {
    add_source(
        builder,
        0,
        U"static void %v_destroy(const goat_native_context_v2_t *g_context, void *g_payload) {",
        prefix);
    add_source(builder, 1, U"%v *g_value = g_payload;", layout->type_name);
    emit_members(builder, 1, layout, VALUE_TO_VIEW(STATIC_STRING(U"g_value")));
    /* The original containing allocation belongs to the release operation. */
    add_static_source(builder, 0, U"}");
}

static void emit_allocate(source_builder_t *builder,
                          const c_owned_layout_t *layout,
                          string_view_t prefix,
                          c_owned_payload_kind_t kind,
                          bool has_destroy) {
    string_view_t type = layout->type_name;
    if (kind == C_OWNED_PAYLOAD_SHARED) {
        add_source(builder,
                   0,
                   U"static inline uint32_t %v_allocate(const goat_native_context_v2_t *g_context, "
                   U"native_shared_t **g_owner, %v **g_out) {",
                   prefix,
                   type);
        add_static_source(builder, 1, U"if (!g_owner || !g_out) return GOAT_NATIVE_BAD_REQUEST;");
        add_static_source(builder, 1, U"native_shared_t *g_block = NULL;");
        if (has_destroy)
            add_source(builder,
                       1,
                       U"uint32_t g_status = goat_native_shared_allocate(g_context, sizeof(%v), "
                       U"%v_destroy, &g_block);",
                       type,
                       prefix);
        else
            add_source(builder,
                       1,
                       U"uint32_t g_status = goat_native_shared_allocate(g_context, sizeof(%v), "
                       U"NULL, &g_block);",
                       type);
        add_static_source(builder, 1, U"if (g_status != GOAT_NATIVE_OK) return g_status;");
        add_source(builder, 1, U"%v *g_value = goat_native_shared_payload(g_block);", type);
        add_source(builder, 1, U"*g_value = (%v){0};", type);
        add_static_source(builder, 1, U"*g_owner = g_block;");
    } else {
        add_source(builder,
                   0,
                   U"static inline uint32_t %v_allocate(const goat_native_context_v2_t *g_context, "
                   U"%v **g_out) {",
                   prefix,
                   type);
        add_static_source(builder, 1, U"if (!g_out) return GOAT_NATIVE_BAD_REQUEST;");
        add_static_source(
            builder,
            1,
            U"if (!goat_native_has_memory_services(g_context)) return GOAT_NATIVE_ABI_MISMATCH;");
        add_source(builder,
                   1,
                   U"%v *g_value = goat_native_allocate(g_context, sizeof(%v));",
                   type,
                   type);
        add_static_source(builder, 1, U"if (!g_value) return GOAT_NATIVE_RESOURCE_LIMIT;");
        add_source(builder, 1, U"*g_value = (%v){0};", type);
    }
    add_static_source(builder, 1, U"*g_out = g_value;");
    add_static_source(builder, 1, U"return GOAT_NATIVE_OK;");
    add_static_source(builder, 0, U"}");
}

static void emit_release(source_builder_t *builder,
                         const c_owned_layout_t *layout,
                         string_view_t prefix,
                         c_owned_payload_kind_t kind,
                         bool has_destroy) {
    if (kind == C_OWNED_PAYLOAD_SHARED) {
        add_source(builder,
                   0,
                   U"static inline uint32_t %v_release(const goat_native_context_v2_t *g_context, "
                   U"native_shared_t *g_owner) {",
                   prefix);
        add_static_source(builder, 1, U"return goat_native_shared_release(g_context, g_owner);");
    } else {
        add_source(builder,
                   0,
                   U"static inline uint32_t %v_release(const goat_native_context_v2_t *g_context, "
                   U"%v *g_value) {",
                   prefix,
                   layout->type_name);
        add_static_source(builder, 1, U"if (!g_value) return GOAT_NATIVE_OK;");
        add_static_source(
            builder,
            1,
            U"if (!goat_native_has_memory_services(g_context)) return GOAT_NATIVE_ABI_MISMATCH;");
        if (has_destroy)
            add_source(builder, 1, U"%v_destroy(g_context, g_value);", prefix);
        add_static_source(builder, 1, U"goat_native_deallocate(g_context, g_value);");
        add_static_source(builder, 1, U"return GOAT_NATIVE_OK;");
    }
    add_static_source(builder, 0, U"}");
}

c_owned_payload_result_t c_generate_owned_payload(const c_owned_layout_t *layout,
                                                  string_view_t prefix,
                                                  c_owned_payload_kind_t kind) {
    if (kind == C_OWNED_PAYLOAD_UNKNOWN)
        return (c_owned_payload_result_t){.status = C_GENERATION_NOT_PROVEN};
    if (!valid_name(prefix)
        || (kind != C_OWNED_PAYLOAD_SHARED && kind != C_OWNED_PAYLOAD_EXCLUSIVE))
        return (c_owned_payload_result_t){.status = C_GENERATION_INVALID_REQUEST};
    layout_validation_t validation = {0};
    bool has_destroy = false;
    c_generation_status_t status = validate(layout, &validation, 0, &has_destroy);
    if (status != C_GENERATION_OK)
        return (c_owned_payload_result_t){.status = status};
    source_builder_t *builder = create_source_builder();
    /* The host allocator promises fundamental alignment, not arbitrary over-alignment. */
    add_source(builder,
               0,
               U"_Static_assert(_Alignof(%v) <= _Alignof(max_align_t), "
               U"\"unsupported native payload alignment\");",
               layout->type_name);
    if (has_destroy)
        emit_destroy(builder, layout, prefix);
    emit_allocate(builder, layout, prefix, kind, has_destroy);
    emit_release(builder, layout, prefix, kind, has_destroy);
    c_owned_payload_result_t result = {.status = C_GENERATION_OK,
                                       .source = build_source(builder),
                                       .has_destroy = has_destroy};
    destroy_source_builder(builder);
    return result;
}

c_generation_result_t c_generate_retention_guard(const c_retention_plan_t *plan,
                                                 string_view_t prefix) {
    if (!plan || !plan->complete || !plan->symbolic_known)
        return (c_generation_result_t){.status = C_GENERATION_NOT_PROVEN};
    if (!valid_name(prefix) || plan->site_count > 128 || (plan->site_count && !plan->sites))
        return (c_generation_result_t){.status = C_GENERATION_INVALID_REQUEST};
    size_t total = 0;
    layout_validation_t validation = {0};
    for (size_t i = 0; i < plan->site_count; ++i) {
        const c_retention_site_t *site = plan->sites + i;
        if (!site->multiplicity_known || site->kind == C_OWNED_PAYLOAD_UNKNOWN)
            return (c_generation_result_t){.status = C_GENERATION_NOT_PROVEN};
        if (!site->site_id
            || (site->kind != C_OWNED_PAYLOAD_SHARED && site->kind != C_OWNED_PAYLOAD_EXCLUSIVE)
            || site->multiplicity > SIZE_MAX - total)
            return (c_generation_result_t){.status = C_GENERATION_INVALID_REQUEST};
        for (size_t j = 0; j < i; ++j)
            if (site->site_id == plan->sites[j].site_id)
                return (c_generation_result_t){.status = C_GENERATION_INVALID_REQUEST};
        bool has_destroy = false;
        c_generation_status_t status = validate(site->layout, &validation, 0, &has_destroy);
        if (status != C_GENERATION_OK)
            return (c_generation_result_t){.status = status};
        total += site->multiplicity;
    }
    /* Do not silently lose part of the independent symbolic budget. A later
       elimination proof can supply a new complete plan with its own bound. */
    if (total != plan->symbolic_upper)
        return (c_generation_result_t){.status = C_GENERATION_NOT_PROVEN};

    source_builder_t *builder = create_source_builder();
    for (size_t i = 0; i < plan->site_count; ++i)
        add_source(builder,
                   0,
                   U"_Static_assert(_Alignof(%v) <= _Alignof(max_align_t), "
                   U"\"unsupported native retention layout alignment\");",
                   plan->sites[i].layout->type_name);
    add_source(builder,
               0,
               U"static inline uint32_t %v_check(size_t g_limit, size_t *g_bytes) {",
               prefix);
    add_static_source(builder, 1, U"if (!g_bytes) return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(builder, 1, U"size_t g_total = 0;");
    /* The adapter has been entered, but the payload body has not. Map every
       rejection to a terminal status, never a retryable resource failure. */
    for (size_t i = 0; i < plan->site_count; ++i) {
        const c_retention_site_t *site = plan->sites + i;
        add_source(builder,
                   1,
                   U"if (goat_native_retention_add(sizeof(%v), _Alignof(%v), %s, "
                   U"UINT64_C(%zu), g_limit, &g_total) != GOAT_NATIVE_OK)",
                   site->layout->type_name,
                   site->layout->type_name,
                   site->kind == C_OWNED_PAYLOAD_SHARED ? U"GOAT_NATIVE_RETENTION_SHARED"
                                                        : U"GOAT_NATIVE_RETENTION_EXCLUSIVE",
                   site->multiplicity);
        add_static_source(builder, 2, U"return GOAT_NATIVE_BAD_REQUEST;");
    }
    add_static_source(builder, 1, U"if (g_total > g_limit) return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(builder, 1, U"*g_bytes = g_total;");
    add_static_source(builder, 1, U"return GOAT_NATIVE_OK;");
    add_static_source(builder, 0, U"}");
    c_generation_result_t result = {.status = C_GENERATION_OK, .source = build_source(builder)};
    destroy_source_builder(builder);
    return result;
}
