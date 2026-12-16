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

static const uint32_t boolean_args[] = {GOAT_NATIVE_BOOL};
static const uint32_t integer[] = {GOAT_NATIVE_I64};
static const uint32_t real[] = {GOAT_NATIVE_F64};
static const uint32_t ir[] = {GOAT_NATIVE_I64, GOAT_NATIVE_F64};
static const uint32_t ri[] = {GOAT_NATIVE_F64, GOAT_NATIVE_I64};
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
    {11, 9, 1, GOAT_NATIVE_I64, integer, print_integer, NULL, 0}};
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
