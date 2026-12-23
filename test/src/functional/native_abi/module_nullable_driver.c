/** @file module_nullable_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Standalone calls of the real module wrapper fixture, suitable for MSan/UBSan.
 */
#include <assert.h>
#include <goat/module_abi.h>

#define DECLARE(id)                                                                                \
    uint32_t GOAT_MODULE_CALL goat_fn_##id##_v2(const goat_module_context_v1 *,                    \
                                                uint32_t,                                          \
                                                uint32_t,                                          \
                                                const goat_module_value_v1 *,                      \
                                                goat_module_value_v1 *)
DECLARE(1);
DECLARE(2);
DECLARE(3);
DECLARE(4);
DECLARE(5);
DECLARE(6);
#undef DECLARE

int main(void) {
    goat_module_string_v1 empty = {0};
    const goat_module_value_v1 values[] = {
        {GOAT_MODULE_INTEGER, 0, 7},
        {GOAT_MODULE_REAL, 0, UINT64_C(0x4004000000000000)},
        {GOAT_MODULE_INTEGER, 0, UINT64_C(9007199254740993)},
        {GOAT_MODULE_BOOLEAN, 0, 1},
        {GOAT_MODULE_CHARACTER, 0, 'A'},
        {GOAT_MODULE_STRING, 0, (uint64_t)(uintptr_t)&empty},
    };
    const goat_module_adapter_v2 adapters[] = {
        goat_fn_1_v2,
        goat_fn_2_v2,
        goat_fn_3_v2,
        goat_fn_4_v2,
        goat_fn_5_v2,
        goat_fn_6_v2,
    };
    const goat_module_value_v1 absent = {0};
    for (size_t i = 0; i < sizeof(adapters) / sizeof(*adapters); ++i) {
        goat_module_value_v1 result;
        assert(adapters[i](NULL, GOAT_MODULE_ABI_VERSION, 1, &absent, &result)
               == GOAT_MODULE_SUCCESS);
        assert(!result.tag && !result.reserved && !result.payload);
        assert(adapters[i](NULL, GOAT_MODULE_ABI_VERSION, 1, values + i, &result)
               == GOAT_MODULE_SUCCESS);
        assert(result.tag == values[i].tag && result.payload == values[i].payload
               && !result.reserved);
        if (i == 2) {
            assert(adapters[i](NULL, GOAT_MODULE_ABI_VERSION, 1, values + 1, &result)
                   == GOAT_MODULE_SUCCESS);
            assert(result.tag == GOAT_MODULE_REAL && result.payload == values[1].payload);
        }
        assert(adapters[i](NULL, GOAT_MODULE_ABI_VERSION, 1, &absent, &result)
               == GOAT_MODULE_SUCCESS);
        assert(!result.tag && !result.payload && !result.reserved);
    }
    return 0;
}
