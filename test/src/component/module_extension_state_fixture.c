/** @file module_extension_state_fixture.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Actual C11 SDK state/callback variants for the internal lifecycle harness.
 */
#include "module_extension_state_fixture.h"

#include "goat/extension.h"

GOAT_MODULE_EXPORT fixture_state_control state_control = {.marker = 1279};

#if STATE_MODE == 1 || STATE_MODE == 2 || STATE_MODE == 5
static goat_extension_status_v1 GOAT_MODULE_CALL init_state(void *data) {
    atomic_fetch_add(&state_control.init_count, 1);
#    if STATE_MODE == 1
    if (!data || (uintptr_t)data % 64 || ((fixture_state *)data)->local)
        return GOAT_EXT_INVALID_ARGUMENT;
#    elif STATE_MODE == 2
    if (data)
        return GOAT_EXT_INVALID_ARGUMENT;
#    else
    (void)data;
    __builtin_trap(); // impossible allocation must never invoke init
#    endif
    if (state_control.init_gate)
        state_control.init_gate(state_control.gate_context);
    return state_control.init_status;
}
#endif

#if STATE_MODE == 1 || STATE_MODE == 3
static void GOAT_MODULE_CALL dispose_state(void *data) {
#    if STATE_MODE == 1
    if (!data || (uintptr_t)data % 64)
        __builtin_trap();
#    else
    if (data)
        __builtin_trap();
#    endif
    atomic_fetch_add(&state_control.dispose_count, 1);
}
#endif

#if STATE_MODE == 1
GOAT_EXTENSION_V1(.state = GOAT_STATE(fixture_state), .init = init_state, .dispose = dispose_state);
#elif STATE_MODE == 2
GOAT_EXTENSION_V1(.init = init_state);
#elif STATE_MODE == 3
GOAT_EXTENSION_V1(.dispose = dispose_state);
#elif STATE_MODE == 4
GOAT_EXTENSION_V1();
#elif STATE_MODE == 5
GOAT_MODULE_EXPORT const goat_extension_descriptor_v1_t goat_extension_descriptor_v1 = {
    .struct_size = sizeof(goat_extension_descriptor_v1_t),
    .abi_version = GOAT_EXTENSION_ABI_V1,
    .min_api_revision = 1,
    .min_api_size = GOAT_EXTENSION_API_V1_REV1_SIZE,
    .state = {SIZE_MAX, 1},
    .init = init_state};
#else
#    error "unknown fixture state mode"
#endif

GOAT_MODULE_EXPORT goat_extension_status_v1 GOAT_MODULE_CALL
journal_next(const goat_extension_api_v1 *api, goat_extension_call_v1 *call) {
    void *data = api->state(call);
#if STATE_MODE == 1
    if (!data)
        return GOAT_EXT_INVALID_ARGUMENT;
    ++((fixture_state *)data)->local;
#else
    if (data)
        return GOAT_EXT_INVALID_ARGUMENT;
#endif
    atomic_fetch_add(&state_control.shared_count, 1);
    return GOAT_EXT_OK;
}
