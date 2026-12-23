/** @file nullable_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Standalone wrapper fixture for sanitizer runs, without interpreter dependencies.
 */
#include <assert.h>
#include <goat/native_abi.h>

int main(void) {
    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    const goat_native_string_view_v2_t empty = {0};
    const goat_native_value_v2_t input[] = {{.type = GOAT_NATIVE_I64, .value.integer = 123},
                                            {.type = GOAT_NATIVE_F64, .value.real = 2.5},
                                            {.type = GOAT_NATIVE_F64, .value.real = 2.5},
                                            {.type = GOAT_NATIVE_BOOL, .value.boolean = 1},
                                            {.type = GOAT_NATIVE_CHAR, .value.character = 65},
                                            {.type = GOAT_NATIVE_STRING, .value.string = &empty}};
    for (size_t i = 0; i < 6; ++i) {
        const goat_native_entry_v2_t *entry = module->entries + 12 + i;
        goat_native_value_v2_t absent = {.type = GOAT_NATIVE_NULL}, out;
        assert(entry->invoke(NULL, GOAT_NATIVE_ABI_VERSION, 1, &absent, &out) == GOAT_NATIVE_OK);
        assert(out.type == GOAT_NATIVE_NULL && !out.value.integer);
        assert(entry->invoke(NULL, GOAT_NATIVE_ABI_VERSION, 1, input + i, &out) == GOAT_NATIVE_OK);
        assert(out.type == input[i].type && goat_native_value_valid(&out));
        assert(entry->invoke(NULL, GOAT_NATIVE_ABI_VERSION, 1, &absent, &out) == GOAT_NATIVE_OK);
        assert(out.type == GOAT_NATIVE_NULL && !out.value.integer);
    }
    return 0;
}
