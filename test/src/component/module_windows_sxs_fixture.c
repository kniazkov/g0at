/** @file module_windows_sxs_fixture.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real SDK export with the accepted journal→badge→ink native imports.
 */
#include "goat/extension.h"

#include <windows.h>

// The independent Windows API compile probe has no per-target definition.
// Actual CMake SDK kits supply MARK=1 or MARK=2, never this fallback.
#ifndef MARK
#    define MARK 0
#endif

__declspec(dllimport) int fixture_badge(void);
__declspec(dllimport) int fixture_badge_path(int, wchar_t *, DWORD);

#ifdef GOAT_TEST_BAD_CONTRACT
static goat_extension_status_v1 GOAT_MODULE_CALL forbidden_init(void *data) {
    (void)data;
    __builtin_trap();
}

GOAT_MODULE_EXPORT const goat_extension_descriptor_v1_t goat_extension_descriptor_v1 = {
    .struct_size = GOAT_TEST_BAD_CONTRACT == 1 ? 4 : sizeof(goat_extension_descriptor_v1_t),
    .abi_version = GOAT_TEST_BAD_CONTRACT == 2 ? 2 : 1,
    .min_api_revision = GOAT_TEST_BAD_CONTRACT == 3 ? 2 : 1,
    .min_api_size = GOAT_TEST_BAD_CONTRACT == 4 ? 4 : GOAT_EXTENSION_API_V1_REV1_SIZE,
    .state = {sizeof(uint32_t), GOAT_TEST_BAD_CONTRACT == 5 ? 3 : _Alignof(uint32_t)},
    .init = forbidden_init};
#else
GOAT_EXTENSION_V1(.state = GOAT_STATE(uint32_t));
#endif
#if defined(GOAT_TEST_BAD_CONTRACT) && GOAT_TEST_BAD_CONTRACT == 6
#    define journal_next journal_absent
#endif

GOAT_MODULE_EXPORT goat_extension_status_v1 GOAT_MODULE_CALL
journal_next(const goat_extension_api_v1 *api, goat_extension_call_v1 *call) {
    if (api->argc(call) != 1)
        return GOAT_EXT_INVALID_ARGUMENT;
    uint32_t *result = api->state(call);
    if (!result)
        return GOAT_EXT_INVALID_ARGUMENT;
    *result = (uint32_t)(MARK * 1000 + fixture_badge());
    return GOAT_EXT_OK;
}

GOAT_MODULE_EXPORT int fixture_journal_path(int depth, wchar_t *path, DWORD capacity) {
    return fixture_badge_path(depth - 1, path, capacity);
}
