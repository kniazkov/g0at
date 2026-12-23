/** @file module_nullable_adapter.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Handwritten module ABI fixtures, linked with the test's independent descriptor.
 */
#include <goat/module_abi.h>
#include <goat/native_types.h>
#include <string.h>

/** @brief Shape is validated by the host; local wrappers never read absent payloads. */
static uint32_t checked(uint32_t contract,
                        uint32_t version,
                        uint32_t count,
                        const goat_module_value_v1 *args,
                        const goat_module_value_v1 *result) {
    if (version != GOAT_MODULE_ABI_VERSION)
        return GOAT_MODULE_ABI_MISMATCH;
    if (!args || !count || !result || args[0].reserved)
        return GOAT_MODULE_BAD_REQUEST;
    return goat_module_contract_accepts(contract, args[0].tag) ? GOAT_MODULE_SUCCESS
                                                               : GOAT_MODULE_TYPE_MISMATCH;
}

#define SCALAR_ADAPTER(name, wrapper, contract, tag_value, c_type)                                 \
    GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL name(const goat_module_context_v1 *ctx,           \
                                                      uint32_t version,                            \
                                                      uint32_t count,                              \
                                                      const goat_module_value_v1 *args,            \
                                                      goat_module_value_v1 *result) {              \
        (void)ctx;                                                                                 \
        uint32_t status = checked(contract, version, count, args, result);                         \
        if (status)                                                                                \
            return status;                                                                         \
        wrapper value;                                                                             \
        value.has_value = args[0].tag != GOAT_MODULE_NULL;                                         \
        if (value.has_value)                                                                       \
            value.value = (c_type)args[0].payload;                                                 \
        goat_module_value_v1 out = {0};                                                            \
        if (value.has_value) {                                                                     \
            out.tag = tag_value;                                                                   \
            out.payload = (uint64_t)value.value;                                                   \
        }                                                                                          \
        *result = out;                                                                             \
        return GOAT_MODULE_SUCCESS;                                                                \
    }
SCALAR_ADAPTER(goat_fn_1_v2,
               native_nullable_integer_t,
               GOAT_MODULE_NULLABLE_INTEGER,
               GOAT_MODULE_INTEGER,
               int64_t)
SCALAR_ADAPTER(goat_fn_4_v2,
               native_nullable_bool_t,
               GOAT_MODULE_NULLABLE_BOOLEAN,
               GOAT_MODULE_BOOLEAN,
               bool)
SCALAR_ADAPTER(goat_fn_5_v2,
               native_nullable_char_t,
               GOAT_MODULE_NULLABLE_CHARACTER,
               GOAT_MODULE_CHARACTER,
               gchar_t)
#undef SCALAR_ADAPTER

GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_2_v2(const goat_module_context_v1 *ctx,
                                                          uint32_t version,
                                                          uint32_t count,
                                                          const goat_module_value_v1 *args,
                                                          goat_module_value_v1 *result) {
    (void)ctx;
    uint32_t status = checked(GOAT_MODULE_NULLABLE_REAL, version, count, args, result);
    if (status)
        return status;
    native_nullable_real_t value;
    value.has_value = args[0].tag != GOAT_MODULE_NULL;
    if (value.has_value)
        memcpy(&value.value, &args[0].payload, sizeof(value.value));
    goat_module_value_v1 out = {0};
    if (value.has_value) {
        out.tag = GOAT_MODULE_REAL;
        memcpy(&out.payload, &value.value, sizeof(value.value));
    }
    *result = out;
    return GOAT_MODULE_SUCCESS;
}

GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_3_v2(const goat_module_context_v1 *ctx,
                                                          uint32_t version,
                                                          uint32_t count,
                                                          const goat_module_value_v1 *args,
                                                          goat_module_value_v1 *result) {
    (void)ctx;
    uint32_t status = checked(GOAT_MODULE_NULLABLE_NUMERIC, version, count, args, result);
    if (status)
        return status;
    native_nullable_numeric_t value;
    value.has_value = args[0].tag != GOAT_MODULE_NULL;
    if (value.has_value) {
        if (args[0].tag == GOAT_MODULE_INTEGER) {
            value.value.kind = NATIVE_NUMERIC_INTEGER;
            memcpy(&value.value.value.integer, &args[0].payload, sizeof(int64_t));
        } else {
            value.value.kind = NATIVE_NUMERIC_REAL;
            memcpy(&value.value.value.real, &args[0].payload, sizeof(double));
        }
    }
    goat_module_value_v1 out = {0};
    if (value.has_value) {
        if (value.value.kind == NATIVE_NUMERIC_INTEGER) {
            out.tag = GOAT_MODULE_INTEGER;
            memcpy(&out.payload, &value.value.value.integer, sizeof(int64_t));
        } else {
            out.tag = GOAT_MODULE_REAL;
            memcpy(&out.payload, &value.value.value.real, sizeof(double));
        }
    }
    *result = out;
    return GOAT_MODULE_SUCCESS;
}

GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_6_v2(const goat_module_context_v1 *ctx,
                                                          uint32_t version,
                                                          uint32_t count,
                                                          const goat_module_value_v1 *args,
                                                          goat_module_value_v1 *result) {
    (void)ctx;
    uint32_t status = checked(GOAT_MODULE_NULLABLE_STRING, version, count, args, result);
    if (status)
        return status;
    native_nullable_string_t value;
    value.has_value = args[0].tag != GOAT_MODULE_NULL;
    if (value.has_value) {
        const goat_module_string_v1 *view =
            (const goat_module_string_v1 *)(uintptr_t)args[0].payload;
        value.value = (native_string_t){(const gchar_t *)view->data, (size_t)view->length, NULL};
    }
    goat_module_value_v1 out = {0};
    if (value.has_value) {
        const goat_module_string_v1 *view =
            (const goat_module_string_v1 *)(uintptr_t)args[0].payload;
        if ((const gchar_t *)view->data != value.value.data || view->length != value.value.length)
            return GOAT_MODULE_BAD_REQUEST;
        /* The original descriptor is borrowed through the outer call. */
        out = args[0];
    }
    *result = out;
    return GOAT_MODULE_SUCCESS;
}

GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_7_v2(const goat_module_context_v1 *ctx,
                                                          uint32_t version,
                                                          uint32_t count,
                                                          const goat_module_value_v1 *args,
                                                          goat_module_value_v1 *result) {
    uint32_t status = checked(GOAT_MODULE_INTEGER, version, count, args, result);
    if (status)
        return status;
    status = goat_module_println_int(ctx, 77);
    if (status)
        return status;
    *result = (goat_module_value_v1){GOAT_MODULE_NULL, 0, 1};
    return GOAT_MODULE_SUCCESS;
}
