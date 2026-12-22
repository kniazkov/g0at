/** @file frozen.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared library built using only the frozen revision 1 ABI.
 */
#include "frozen_extension_v1.h"

FROZEN_EXPORT const frozen_descriptor goat_extension_descriptor_v1 = {
    .struct_size = sizeof(frozen_descriptor),
    .abi_version = 1u,
    .min_api_revision = 1u,
    .min_api_size = offsetof(frozen_api, state) + sizeof(((frozen_api *)0)->state)};

FROZEN_EXPORT uint32_t FROZEN_CALL frozen_read(const frozen_api *api, frozen_call *call) {
    if (api->api_revision < 1u || api->struct_size < goat_extension_descriptor_v1.min_api_size)
        return 2u; // Test sentinel: a host lacking the prefix cannot invoke the service.
    return api->argc(call) + *(const uint32_t *)api->state(call);
}
