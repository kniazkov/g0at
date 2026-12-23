/** @file provider.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Observable nonrecursive adapters for CALL integration tests.
 */
#include <goat/native_abi.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#    include <windows.h>
#endif

static int64_t calls;

static uint32_t GOAT_NATIVE_CALL identity(const goat_native_context_v2_t *allocator,
                                          uint32_t version,
                                          uint32_t count,
                                          const goat_native_value_v2_t *args,
                                          goat_native_value_v2_t *result) {
    (void)allocator;
    unsigned char *scratch = goat_native_allocate(allocator, 4096);
    scratch[4095] = 42;
    void *early = goat_native_allocate(allocator, 31);
    goat_native_deallocate(allocator, early);
    calls++;
    if (version != GOAT_NATIVE_ABI_VERSION || count < 1 || args[0].reserved)
        return GOAT_NATIVE_BAD_REQUEST;
    *result = args[0];
    return GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL difference(const goat_native_context_v2_t *allocator,
                                            uint32_t version,
                                            uint32_t count,
                                            const goat_native_value_v2_t *args,
                                            goat_native_value_v2_t *result) {
    (void)allocator;
    unsigned char *scratch = goat_native_allocate(allocator, 4096);
    scratch[4095] = 42;
    void *early = goat_native_allocate(allocator, 31);
    goat_native_deallocate(allocator, early);
    calls++;
    if (version != GOAT_NATIVE_ABI_VERSION || count != 2 || args[0].reserved || args[1].reserved)
        return GOAT_NATIVE_BAD_REQUEST;
    double a = args[0].type == GOAT_NATIVE_I64 ? (double)args[0].value.integer : args[0].value.real;
    double b = args[1].type == GOAT_NATIVE_I64 ? (double)args[1].value.integer : args[1].value.real;
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = a - b};
    return GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL constant(const goat_native_context_v2_t *allocator,
                                          uint32_t version,
                                          uint32_t count,
                                          const goat_native_value_v2_t *args,
                                          goat_native_value_v2_t *result) {
    (void)allocator;
    unsigned char *scratch = goat_native_allocate(allocator, 4096);
    scratch[4095] = 42;
    void *early = goat_native_allocate(allocator, 31);
    goat_native_deallocate(allocator, early);
    calls++;
    if (version != GOAT_NATIVE_ABI_VERSION || (count && !args))
        return GOAT_NATIVE_BAD_REQUEST;
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 42};
    return GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL failure(const goat_native_context_v2_t *allocator,
                                         uint32_t version,
                                         uint32_t count,
                                         const goat_native_value_v2_t *args,
                                         goat_native_value_v2_t *result) {
    (void)allocator;
    unsigned char *scratch = goat_native_allocate(allocator, 4096);
    scratch[4095] = 42;
    void *early = goat_native_allocate(allocator, 31);
    goat_native_deallocate(allocator, early);
    calls++;
    if (version != GOAT_NATIVE_ABI_VERSION || count != 1)
        return GOAT_NATIVE_BAD_REQUEST;
    int64_t mode = args[0].value.integer;
    if (mode == 9 || mode == 10) {
        uint32_t status = mode == 9 ? GOAT_NATIVE_BAD_REQUEST
                                    : goat_native_request_exit(allocator, 1, GOAT_NATIVE_I64, 256);
        goat_native_report_frame(allocator, 2);
        goat_native_report_frame(allocator, UINT32_MAX);
        goat_native_report_frame(allocator, 0);
        for (unsigned i = 0; i < 64; ++i)
            goat_native_report_frame(allocator, 3);
        return status;
    }
    if (mode < 6)
        return (uint32_t)mode;
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 999};
    if (mode == 6)
        result->reserved = 1;
    if (mode == 7)
        result->type = GOAT_NATIVE_F64;
    return mode == 8 ? 99 : GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL counter(const goat_native_context_v2_t *allocator,
                                         uint32_t version,
                                         uint32_t count,
                                         const goat_native_value_v2_t *args,
                                         goat_native_value_v2_t *result) {
    (void)allocator;
    (void)version;
    (void)count;
    (void)args;
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = calls};
    return GOAT_NATIVE_OK;
}

/** Stand in for a nested output service. The counter is visible to the test host. */
static uint32_t nested_effect(const goat_native_context_v2_t *context) {
    uint32_t status = goat_native_begin_effect(context);
    if (status == GOAT_NATIVE_OK)
        ++calls;
    return status;
}

static uint32_t GOAT_NATIVE_CALL limited(const goat_native_context_v2_t *allocator,
                                         uint32_t version,
                                         uint32_t count,
                                         const goat_native_value_v2_t *args,
                                         goat_native_value_v2_t *result) {
    goat_native_allocate(allocator, 91);
    (void)version;
    if (count && args[0].value.integer >= 41) {
        uint32_t status = nested_effect(allocator);
        if (status != GOAT_NATIVE_OK)
            return status;
        if (args[0].value.integer == 256)
            return goat_native_request_exit(allocator, 1, GOAT_NATIVE_I64, 256);
        if (args[0].value.integer == 42)
            return GOAT_NATIVE_EXTERNAL_ERROR;
        if (args[0].value.integer == 43) {
            *result = args[0];
            return GOAT_NATIVE_OK;
        }
    }
    return GOAT_NATIVE_RESOURCE_LIMIT;
}

/** @brief A corrupt provider must not smuggle a noncanonical boolean into the VM. */
static uint32_t GOAT_NATIVE_CALL malformed_boolean(const goat_native_context_v2_t *context,
                                                   uint32_t version,
                                                   uint32_t count,
                                                   const goat_native_value_v2_t *args,
                                                   goat_native_value_v2_t *result) {
    (void)version;
    (void)count;
    (void)args;
    goat_native_allocate(context, 37);
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_BOOL, .value.boolean = 2};
    return GOAT_NATIVE_OK;
}

/** @brief Checks every original actual value, including ignored and null extras. */
static uint32_t GOAT_NATIVE_CALL actual_payload(const goat_native_context_v2_t *context,
                                                uint32_t version,
                                                uint32_t count,
                                                const goat_native_value_v2_t *args,
                                                goat_native_value_v2_t *result) {
    (void)context;
    calls++;
    if (version != GOAT_NATIVE_ABI_VERSION || count != 6 || !args || args[0].type != GOAT_NATIVE_I64
        || args[0].value.integer != 17 || args[1].type != GOAT_NATIVE_F64
        || args[1].value.real != 2.5 || args[2].type != GOAT_NATIVE_BOOL
        || args[2].value.boolean != 1 || args[3].type != GOAT_NATIVE_CHAR
        || args[3].value.character != 'x' || args[4].type != GOAT_NATIVE_STRING
        || !args[4].value.string || args[4].value.string->length != 2
        || args[4].value.string->data[0] != 'o' || args[4].value.string->data[1] != 'k'
        || args[5].type != GOAT_NATIVE_NULL || args[5].value.integer != 0)
        return GOAT_NATIVE_BAD_REQUEST;
    for (uint32_t i = 0; i < count; i++) {
        if (args[i].reserved)
            return GOAT_NATIVE_BAD_REQUEST;
    }
    *result = args[0];
    return GOAT_NATIVE_OK;
}

/** Manually bound until Goat call lowering can prove the builtin identity. */
static uint32_t GOAT_NATIVE_CALL print_integer(const goat_native_context_v2_t *context,
                                               uint32_t version,
                                               uint32_t count,
                                               const goat_native_value_v2_t *args,
                                               goat_native_value_v2_t *result) {
    if (version != GOAT_NATIVE_ABI_VERSION || count != 1 || args[0].type != GOAT_NATIVE_I64)
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = goat_native_println_int(context, args[0].value.integer);
    if (status == GOAT_NATIVE_OK)
        *result = args[0];
    return status;
}

/** The inactive wrapper payload is deliberately not initialized or copied. */
#define NULLABLE_IDENTITY(name, wrapper, contract, tag, field)                                     \
    static uint32_t GOAT_NATIVE_CALL name(const goat_native_context_v2_t *context,                 \
                                          uint32_t version,                                        \
                                          uint32_t count,                                          \
                                          const goat_native_value_v2_t *args,                      \
                                          goat_native_value_v2_t *result) {                        \
        (void)context;                                                                             \
        if (version != GOAT_NATIVE_ABI_VERSION || !args || !count || !result)                      \
            return GOAT_NATIVE_BAD_REQUEST;                                                        \
        if (!goat_native_contract_accepts(contract, args[0].type))                                 \
            return GOAT_NATIVE_TYPE_MISMATCH;                                                      \
        if (!goat_native_value_valid(args))                                                        \
            return GOAT_NATIVE_BAD_REQUEST;                                                        \
        wrapper value;                                                                             \
        value.has_value = args[0].type != GOAT_NATIVE_NULL;                                        \
        if (value.has_value)                                                                       \
            value.value = args[0].value.field;                                                     \
        goat_native_value_v2_t output = {.type = GOAT_NATIVE_NULL};                                \
        if (value.has_value) {                                                                     \
            output.type = tag;                                                                     \
            output.value.field = value.value;                                                      \
        }                                                                                          \
        ++calls;                                                                                   \
        *result = output;                                                                          \
        return GOAT_NATIVE_OK;                                                                     \
    }

NULLABLE_IDENTITY(nullable_i64,
                  native_nullable_integer_t,
                  GOAT_NATIVE_NULLABLE_I64,
                  GOAT_NATIVE_I64,
                  integer)
NULLABLE_IDENTITY(nullable_f64,
                  native_nullable_real_t,
                  GOAT_NATIVE_NULLABLE_F64,
                  GOAT_NATIVE_F64,
                  real)
NULLABLE_IDENTITY(nullable_bool,
                  native_nullable_bool_t,
                  GOAT_NATIVE_NULLABLE_BOOL,
                  GOAT_NATIVE_BOOL,
                  boolean)
NULLABLE_IDENTITY(nullable_char,
                  native_nullable_char_t,
                  GOAT_NATIVE_NULLABLE_CHAR,
                  GOAT_NATIVE_CHAR,
                  character)
#undef NULLABLE_IDENTITY

static uint32_t GOAT_NATIVE_CALL nullable_numeric(const goat_native_context_v2_t *context,
                                                  uint32_t version,
                                                  uint32_t count,
                                                  const goat_native_value_v2_t *args,
                                                  goat_native_value_v2_t *result) {
    (void)context;
    if (version != GOAT_NATIVE_ABI_VERSION || !args || !count || !result)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_contract_accepts(GOAT_NATIVE_NULLABLE_NUMERIC, args[0].type))
        return GOAT_NATIVE_TYPE_MISMATCH;
    if (!goat_native_value_valid(args))
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_numeric_t value;
    value.has_value = args[0].type != GOAT_NATIVE_NULL;
    if (value.has_value) {
        if (args[0].type == GOAT_NATIVE_I64) {
            value.value.kind = NATIVE_NUMERIC_INTEGER;
            value.value.value.integer = args[0].value.integer;
        } else {
            value.value.kind = NATIVE_NUMERIC_REAL;
            value.value.value.real = args[0].value.real;
        }
    }
    goat_native_value_v2_t output = {.type = GOAT_NATIVE_NULL};
    if (value.has_value) {
        if (value.value.kind == NATIVE_NUMERIC_INTEGER) {
            output.type = GOAT_NATIVE_I64;
            output.value.integer = value.value.value.integer;
        } else {
            output.type = GOAT_NATIVE_F64;
            output.value.real = value.value.value.real;
        }
    }
    ++calls;
    *result = output;
    return GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL nullable_string(const goat_native_context_v2_t *context,
                                                 uint32_t version,
                                                 uint32_t count,
                                                 const goat_native_value_v2_t *args,
                                                 goat_native_value_v2_t *result) {
    (void)context;
    if (version != GOAT_NATIVE_ABI_VERSION || !args || !count || !result)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_contract_accepts(GOAT_NATIVE_NULLABLE_STRING, args[0].type))
        return GOAT_NATIVE_TYPE_MISMATCH;
    if (!goat_native_value_valid(args))
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_string_t value;
    value.has_value = args[0].type != GOAT_NATIVE_NULL;
    if (value.has_value)
        value.value =
            (native_string_t){args[0].value.string->data, args[0].value.string->length, NULL};
    goat_native_value_v2_t output = {.type = GOAT_NATIVE_NULL};
    if (value.has_value) {
        /* Identity returns the already-live borrowed descriptor, never a local pointer. */
        if (value.value.data != args[0].value.string->data
            || value.value.length != args[0].value.string->length)
            return GOAT_NATIVE_BAD_REQUEST;
        output.type = GOAT_NATIVE_STRING;
        output.value.string = args[0].value.string;
    }
    ++calls;
    *result = output;
    return GOAT_NATIVE_OK;
}

/** Simulates observable work followed by malformed success or partial failure output. */
static uint32_t GOAT_NATIVE_CALL nullable_failure(const goat_native_context_v2_t *context,
                                                  uint32_t version,
                                                  uint32_t count,
                                                  const goat_native_value_v2_t *args,
                                                  goat_native_value_v2_t *result) {
    if (version != GOAT_NATIVE_ABI_VERSION || !args || !count || !result)
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = nested_effect(context);
    if (status != GOAT_NATIVE_OK)
        return status;
    switch (args[0].value.integer) {
        case 0:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL, .value.integer = 1};
            break;
        case 1:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL, .reserved = 1};
            break;
        case 2:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_NULLABLE_I64};
            break;
        case 3:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_F64};
            break;
        case 5:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_BOOL, .value.boolean = 2};
            break;
        case 6:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_STRING, .value.string = NULL};
            break;
        default:
            *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_STRING};
            return GOAT_NATIVE_EXTERNAL_ERROR;
    }
    return GOAT_NATIVE_OK;
}

static const uint32_t boolean_args[] = {GOAT_NATIVE_BOOL};
static const uint32_t integer[] = {GOAT_NATIVE_I64};
static const uint32_t real[] = {GOAT_NATIVE_F64};
static const uint32_t ir[] = {GOAT_NATIVE_I64, GOAT_NATIVE_F64};
static const uint32_t ri[] = {GOAT_NATIVE_F64, GOAT_NATIVE_I64};
static const uint32_t nullable_i64_args[] = {GOAT_NATIVE_NULLABLE_I64};
static const uint32_t nullable_f64_args[] = {GOAT_NATIVE_NULLABLE_F64};
static const uint32_t nullable_numeric_args[] = {GOAT_NATIVE_NULLABLE_NUMERIC};
static const uint32_t nullable_bool_args[] = {GOAT_NATIVE_NULLABLE_BOOL};
static const uint32_t nullable_char_args[] = {GOAT_NATIVE_NULLABLE_CHAR};
static const uint32_t nullable_string_args[] = {GOAT_NATIVE_NULLABLE_STRING};
static const goat_native_entry_v2_t entries[] = {
    {0, 1, 1, GOAT_NATIVE_I64, integer, identity, NULL, GOAT_NATIVE_PURE},
    {1, 1, 1, GOAT_NATIVE_F64, real, identity, NULL, GOAT_NATIVE_PURE},
    {2, 2, 2, GOAT_NATIVE_F64, ir, difference, NULL, GOAT_NATIVE_PURE},
    {3, 2, 2, GOAT_NATIVE_F64, ri, difference, NULL, GOAT_NATIVE_PURE},
    {4, 3, 0, GOAT_NATIVE_I64, NULL, constant, NULL, GOAT_NATIVE_PURE},
    {5, 4, 1, GOAT_NATIVE_I64, integer, failure, NULL, 0},
    {6, 5, 1, GOAT_NATIVE_I64, integer, identity, NULL, GOAT_NATIVE_PURE},
    {7, 90, 0, GOAT_NATIVE_I64, NULL, counter, NULL, 0},
    {8, 6, 1, GOAT_NATIVE_I64, integer, limited, NULL, GOAT_NATIVE_PURE},
    {9, 7, 1, GOAT_NATIVE_BOOL, boolean_args, malformed_boolean, NULL, GOAT_NATIVE_PURE},
    {10, 8, 1, GOAT_NATIVE_I64, integer, actual_payload, NULL, GOAT_NATIVE_PURE},
    {11, 9, 1, GOAT_NATIVE_I64, integer, print_integer, NULL, 0},
    {12, 10, 1, GOAT_NATIVE_NULLABLE_I64, nullable_i64_args, nullable_i64, NULL, 0},
    {13, 11, 1, GOAT_NATIVE_NULLABLE_F64, nullable_f64_args, nullable_f64, NULL, 0},
    {14, 12, 1, GOAT_NATIVE_NULLABLE_NUMERIC, nullable_numeric_args, nullable_numeric, NULL, 0},
    {15, 13, 1, GOAT_NATIVE_NULLABLE_BOOL, nullable_bool_args, nullable_bool, NULL, 0},
    {16, 14, 1, GOAT_NATIVE_NULLABLE_CHAR, nullable_char_args, nullable_char, NULL, 0},
    {17, 15, 1, GOAT_NATIVE_NULLABLE_STRING, nullable_string_args, nullable_string, NULL, 0},
    {18, 16, 1, GOAT_NATIVE_NULLABLE_I64, nullable_i64_args, nullable_i64, NULL, 0},
    {19, 16, 1, GOAT_NATIVE_NULLABLE_F64, nullable_f64_args, nullable_f64, NULL, 0},
    {20, 16, 1, GOAT_NATIVE_I64, integer, identity, NULL, 0},
    {21, 17, 1, GOAT_NATIVE_NULLABLE_I64, integer, nullable_failure, NULL, GOAT_NATIVE_PURE},
    {22, 18, 1, GOAT_NATIVE_NULLABLE_BOOL, integer, nullable_failure, NULL, GOAT_NATIVE_PURE},
    {23, 19, 1, GOAT_NATIVE_NULLABLE_STRING, integer, nullable_failure, NULL, GOAT_NATIVE_PURE}};
static const goat_native_module_v2_t module = {GOAT_NATIVE_ABI_VERSION,
                                               sizeof(goat_native_module_v2_t),
                                               sizeof(goat_native_value_v2_t),
                                               _Alignof(goat_native_value_v2_t),
                                               sizeof(goat_native_entry_v2_t),
                                               sizeof(void *),
                                               sizeof(entries) / sizeof(*entries),
                                               entries};

GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL
goat_native_query_v2(uint32_t version) {
    return version == GOAT_NATIVE_ABI_VERSION ? &module : NULL;
}

__attribute__((destructor)) static void unloaded(void) {
#ifdef _WIN32
    char path[4096];
    if (!GetEnvironmentVariableA("GOAT_CALL_UNLOAD", path, sizeof(path)))
        return;
#else
    const char *path = getenv("GOAT_CALL_UNLOAD");
    if (!path)
        return;
#endif
    FILE *file = fopen(path, "ab");
    if (file) {
        fputc('x', file);
        fclose(file);
    }
}
