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

GOAT_EXTENSION_V1(.state = GOAT_STATE(uint32_t));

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
