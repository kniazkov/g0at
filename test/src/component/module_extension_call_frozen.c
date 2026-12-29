/** @file module_extension_call_frozen.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Read and call the real v1 host table using the independent frozen SDK.
 */
#include "../../extension_abi/frozen_extension_v1.h"

#include <stdbool.h>
#include <string.h>

/** An independently compiled consumer must use only the frozen offsets and
 * calling convention. Copy bytes to avoid aliasing unrelated C structure types. */
bool check_frozen_extension_call(const void *table, void *call, uint32_t argc, void *state) {
    uint32_t extent;
    memcpy(&extent, table, sizeof(extent));
    if (extent < sizeof(frozen_api))
        return false;
    frozen_api api;
    memcpy(&api, table, sizeof(api));
    return api.struct_size == sizeof(api) && api.api_revision == 1 && api.argc && api.state
           && api.argc(call) == argc && api.state(call) == state;
}
