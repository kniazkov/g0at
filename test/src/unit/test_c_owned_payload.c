/** @file test_c_owned_payload.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Validate explicit ownership plans and generate executable C test fragments.
 */
#include "test_c_owned_payload.h"

#include "codegen/c_owned_payload.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "test_macro.h"

#define NAME_INIT(text)                                                                            \
    { .data = U##text, .length = sizeof(U##text) / sizeof(gchar_t) - 1 }
#define NAME(text) ((string_view_t)NAME_INIT(text))

static const c_owned_field_t leaf_fields[] = {
    {.name = NAME_INIT("g_data"), .kind = C_OWNED_FIELD_PLAIN},
};
static const c_owned_layout_t leaf = {.type_name = NAME_INIT("g_leaf"),
                                      .fields = leaf_fields,
                                      .field_count = 1,
                                      .proven = true};
static const c_owned_field_t inner_fields[] = {
    {.name = NAME_INIT("g_child"), .kind = C_OWNED_FIELD_SHARED_BLOCK},
};
static const c_owned_layout_t inner = {.type_name = NAME_INIT("g_inner"),
                                       .fields = inner_fields,
                                       .field_count = 1,
                                       .proven = true};
static const c_owned_field_t record_fields[] = {
    {.name = NAME_INIT("g_plain"), .kind = C_OWNED_FIELD_PLAIN},
    {.name = NAME_INIT("g_borrow"), .kind = C_OWNED_FIELD_BORROWED},
    {.name = NAME_INIT("g_first"), .kind = C_OWNED_FIELD_SHARED_BLOCK},
    {.name = NAME_INIT("g_view"), .kind = C_OWNED_FIELD_SHARED_STRING},
    {.name = NAME_INIT("g_optional"), .kind = C_OWNED_FIELD_NULLABLE_STRING},
    {.name = NAME_INIT("g_raw"), .kind = C_OWNED_FIELD_EXCLUSIVE_BUFFER},
    {.name = NAME_INIT("g_buffer"), .kind = C_OWNED_FIELD_EXCLUSIVE_STRING},
    {.name = NAME_INIT("g_inline"), .kind = C_OWNED_FIELD_INLINE, .nested = &inner},
    {.name = NAME_INIT("g_exclusive"), .kind = C_OWNED_FIELD_EXCLUSIVE_PAYLOAD, .nested = &inner},
};
static const c_owned_layout_t record = {
    .type_name = NAME_INIT("g_record"),
    .fields = record_fields,
    .field_count = sizeof(record_fields) / sizeof(*record_fields),
    .proven = true,
};

static const c_owned_field_t cycle_fields[] = {
    {.name = NAME_INIT("g_next"), .kind = C_OWNED_FIELD_SHARED_BLOCK},
    {.name = NAME_INIT("g_leaf"), .kind = C_OWNED_FIELD_SHARED_BLOCK},
    {.name = NAME_INIT("g_extra"), .kind = C_OWNED_FIELD_EXCLUSIVE_PAYLOAD, .nested = &leaf},
};
static const c_owned_layout_t cycle = {.type_name = NAME_INIT("g_cycle"),
                                       .fields = cycle_fields,
                                       .field_count = 3,
                                       .proven = true};
static const c_retention_site_t budget_sites[] = {
    {1, &cycle, C_OWNED_PAYLOAD_SHARED, 3, true},
    {2, &cycle, C_OWNED_PAYLOAD_SHARED, 3, true},
    /* Both pair members retain this one shared descendant, not two allocations. */
    {3, &leaf, C_OWNED_PAYLOAD_SHARED, 3, true},
    {4, &leaf, C_OWNED_PAYLOAD_EXCLUSIVE, 3, true},
};
static const c_retention_plan_t budget_plan = {.sites = budget_sites,
                                               .site_count = 4,
                                               .symbolic_upper = 12,
                                               .symbolic_known = true,
                                               .complete = true};
/* The cleanup fixture has a shared descendant which itself owns another
   allocation; both cycle members refer to that one descendant. */
static const c_retention_site_t cleanup_sites[] = {
    {1, &cycle, C_OWNED_PAYLOAD_SHARED, 3, true},
    {2, &cycle, C_OWNED_PAYLOAD_SHARED, 3, true},
    {3, &cycle, C_OWNED_PAYLOAD_SHARED, 3, true},
    {4, &leaf, C_OWNED_PAYLOAD_EXCLUSIVE, 3, true},
};
static const c_retention_plan_t cleanup_plan = {.sites = cleanup_sites,
                                                .site_count = 4,
                                                .symbolic_upper = 12,
                                                .symbolic_known = true,
                                                .complete = true};
static const c_retention_site_t overflow_site = {1, &cycle, C_OWNED_PAYLOAD_SHARED, SIZE_MAX, true};
static const c_retention_plan_t overflow_plan = {.sites = &overflow_site,
                                                 .site_count = 1,
                                                 .symbolic_upper = SIZE_MAX,
                                                 .symbolic_known = true,
                                                 .complete = true};
static const c_retention_plan_t zero_plan = {.symbolic_known = true, .complete = true};

static bool rejected_guard(c_generation_result_t result, c_generation_status_t status) {
    bool ok = result.status == status && !result.source.data;
    if (result.source.data)
        FREE_STRING(result.source);
    return ok;
}

bool test_c_retention_guard(void) {
    c_generation_result_t result = c_generate_retention_guard(&budget_plan, NAME("g_budget"));
    c_generation_result_t repeat = c_generate_retention_guard(&budget_plan, NAME("g_budget"));
    ASSERT(result.status == C_GENERATION_OK && repeat.status == C_GENERATION_OK);
    ASSERT(string_view_equals(VALUE_TO_VIEW(result.source), VALUE_TO_VIEW(repeat.source)));
    ASSERT(STRSTR(result.source.data, U"sizeof(g_cycle), _Alignof(g_cycle)"));
    ASSERT(STRSTR(result.source.data, U"GOAT_NATIVE_RETENTION_EXCLUSIVE, UINT64_C(3)"));
    ASSERT(STRSTR(result.source.data, U"return GOAT_NATIVE_BAD_REQUEST;"));
    ASSERT(!STRSTR(result.source.data, U"goat_native_allocate("));
    ASSERT(!STRSTR(result.source.data, U"return GOAT_NATIVE_RESOURCE_LIMIT"));
    FREE_STRING(result.source);
    FREE_STRING(repeat.source);

    c_retention_plan_t plan = budget_plan;
    plan.symbolic_known = false;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_NOT_PROVEN));
    plan = budget_plan;
    plan.complete = false;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_NOT_PROVEN));
    plan = budget_plan;
    plan.symbolic_upper = 11;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_NOT_PROVEN));
    c_retention_site_t sites[4];
    memcpy(sites, budget_sites, sizeof(sites));
    plan = budget_plan;
    plan.sites = sites;
    sites[0].multiplicity_known = false;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_NOT_PROVEN));
    sites[0] = budget_sites[0];
    sites[0].site_id = sites[1].site_id;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_INVALID_REQUEST));
    sites[0] = budget_sites[0];
    sites[0].layout = NULL;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_NOT_PROVEN));
    sites[0] = budget_sites[0];
    sites[0].multiplicity = SIZE_MAX;
    ASSERT(rejected_guard(c_generate_retention_guard(&plan, NAME("g_guard")),
                          C_GENERATION_INVALID_REQUEST));
    return true;
}

static bool rejected(c_owned_payload_result_t result, c_generation_status_t status) {
    bool ok = result.status == status && !result.source.data && !result.has_destroy;
    if (result.source.data)
        FREE_STRING(result.source);
    return ok;
}

bool test_c_owned_payload(void) {
    c_owned_payload_result_t shared =
        c_generate_owned_payload(&record, NAME("g_shared"), C_OWNED_PAYLOAD_SHARED);
    c_owned_payload_result_t repeat =
        c_generate_owned_payload(&record, NAME("g_shared"), C_OWNED_PAYLOAD_SHARED);
    c_owned_payload_result_t exclusive =
        c_generate_owned_payload(&record, NAME("g_exclusive"), C_OWNED_PAYLOAD_EXCLUSIVE);
    c_owned_payload_result_t plain =
        c_generate_owned_payload(&leaf, NAME("g_leaf_shared"), C_OWNED_PAYLOAD_SHARED);
    ASSERT(shared.status == C_GENERATION_OK && shared.has_destroy);
    ASSERT(repeat.status == C_GENERATION_OK
           && string_view_equals(VALUE_TO_VIEW(shared.source), VALUE_TO_VIEW(repeat.source)));
    ASSERT(exclusive.status == C_GENERATION_OK && exclusive.has_destroy);
    ASSERT(plain.status == C_GENERATION_OK && !plain.has_destroy);
    ASSERT(STRSTR(shared.source.data, U"g_shared_destroy"));
    ASSERT(STRSTR(shared.source.data, U"_Alignof(g_record) <= _Alignof(max_align_t)"));
    ASSERT(STRSTR(shared.source.data, U"sizeof(g_record), g_shared_destroy"));
    ASSERT(STRSTR(shared.source.data, U".has_value"));
    ASSERT(STRSTR(shared.source.data, U".value.owner"));
    ASSERT(!STRSTR(shared.source.data, U"g_borrow"));
    ASSERT(!STRSTR(shared.source.data, U"g_plain"));
    ASSERT(!STRSTR(shared.source.data, U"object_t"));
    ASSERT(!STRSTR(exclusive.source.data, U"goat_native_shared_allocate"));
    ASSERT(STRSTR(exclusive.source.data, U"goat_native_allocate(g_context, sizeof(g_record))"));
    ASSERT(STRSTR(plain.source.data, U"sizeof(g_leaf), NULL"));
    ASSERT(!STRSTR(plain.source.data, U"_destroy"));
    FREE_STRING(shared.source);
    FREE_STRING(repeat.source);
    FREE_STRING(exclusive.source);
    FREE_STRING(plain.source);

    ASSERT(rejected(c_generate_owned_payload(&record, NAME("g_bad"), C_OWNED_PAYLOAD_UNKNOWN),
                    C_GENERATION_NOT_PROVEN));
    ASSERT(rejected(c_generate_owned_payload(&record, NAME("g_bad;"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_INVALID_REQUEST));
    c_owned_layout_t unproved = record;
    unproved.proven = false;
    ASSERT(rejected(c_generate_owned_payload(&unproved, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_NOT_PROVEN));
    c_owned_field_t fields[2] = {{.name = NAME("g_x"), .kind = C_OWNED_FIELD_UNKNOWN},
                                 {.name = NAME("g_y"), .kind = C_OWNED_FIELD_PLAIN}};
    c_owned_layout_t invalid = {.type_name = NAME("g_bad_layout"),
                                .fields = fields,
                                .field_count = 2,
                                .proven = true};
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_NOT_PROVEN));
    fields[0].kind = C_OWNED_FIELD_INLINE;
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_NOT_PROVEN));
    fields[0].nested = &invalid; /* A by-value cycle cannot be a concrete C layout. */
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_INVALID_REQUEST));
    fields[0].kind = C_OWNED_FIELD_SHARED_BLOCK;
    fields[0].nested = NULL;
    fields[1].name = fields[0].name; /* Never release a field twice. */
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_INVALID_REQUEST));
    fields[1].name = NAME("g_y; injected");
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_INVALID_REQUEST));
    invalid.field_count = 129;
    ASSERT(rejected(c_generate_owned_payload(&invalid, NAME("g_bad"), C_OWNED_PAYLOAD_SHARED),
                    C_GENERATION_INVALID_REQUEST));
    return true;
}

bool write_c_owned_payload_tests(const char *filename) {
    source_builder_t *builder = create_source_builder();

    const struct {
        const c_owned_layout_t *layout;
        string_view_t prefix;
        c_owned_payload_kind_t kind;
    } cases[] = {
        {&leaf, NAME("g_leaf_shared"), C_OWNED_PAYLOAD_SHARED},
        {&leaf, NAME("g_leaf_exclusive"), C_OWNED_PAYLOAD_EXCLUSIVE},
        {&record, NAME("g_shared"), C_OWNED_PAYLOAD_SHARED},
        {&record, NAME("g_exclusive"), C_OWNED_PAYLOAD_EXCLUSIVE},
        {&cycle, NAME("g_cycle_shared"), C_OWNED_PAYLOAD_SHARED},
    };

    bool success = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        c_owned_payload_result_t result =
            c_generate_owned_payload(cases[i].layout, cases[i].prefix, cases[i].kind);
        if (result.status != C_GENERATION_OK) {
            success = false;
            break;
        }
        add_formatted_source(builder, 0, result.source);
    }

    const struct {
        const c_retention_plan_t *plan;
        string_view_t prefix;
    } guards[] = {{&budget_plan, NAME("g_budget")},
                  {&cleanup_plan, NAME("g_cleanup_budget")},
                  {&overflow_plan, NAME("g_overflow")},
                  {&zero_plan, NAME("g_zero")}};

    for (size_t i = 0; success && i < sizeof(guards) / sizeof(*guards); ++i) {
        c_generation_result_t result = c_generate_retention_guard(guards[i].plan, guards[i].prefix);
        success = result.status == C_GENERATION_OK;
        if (success)
            add_formatted_source(builder, 0, result.source);
    }
    if (success) {
        string_value_t contents = build_source(builder);
        success = write_utf8_file(filename, contents.data);
        FREE_STRING(contents);
    }
    destroy_source_builder(builder);
    return success;
}
