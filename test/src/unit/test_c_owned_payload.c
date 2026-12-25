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
    if (success) {
        string_value_t contents = build_source(builder);
        success = write_utf8_file(filename, contents.data);
        FREE_STRING(contents);
    }
    destroy_source_builder(builder);
    return success;
}
