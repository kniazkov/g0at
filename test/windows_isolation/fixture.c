/** @file fixture.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Distinguishable, same-named PE libraries with real static imports.
 */
#include <windows.h>

#if ROLE_ink
static LONG count;

__declspec(dllexport) int fixture_ink(void) {
    return MARK * 10 + (int)InterlockedIncrement(&count);
}

__declspec(dllexport) int fixture_ink_path(wchar_t *path, DWORD capacity) {
    HMODULE module;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                  | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (const wchar_t *)fixture_ink,
                              &module)
           && GetModuleFileNameW(module, path, capacity) > 0;
}
#elif ROLE_badge
__declspec(dllimport) int fixture_ink(void);
__declspec(dllimport) int fixture_ink_path(wchar_t *, DWORD);

__declspec(dllexport) int fixture_badge(void) {
    return MARK * 100 + fixture_ink();
}

__declspec(dllexport) int fixture_badge_path(int depth, wchar_t *path, DWORD capacity) {
    if (depth != 0)
        return fixture_ink_path(path, capacity);
    HMODULE module;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                  | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (const wchar_t *)fixture_badge,
                              &module)
           && GetModuleFileNameW(module, path, capacity) > 0;
}
#elif ROLE_journal
__declspec(dllimport) int fixture_badge(void);
__declspec(dllimport) int fixture_badge_path(int, wchar_t *, DWORD);

__declspec(dllexport) int fixture_journal(void) {
    return MARK * 1000 + fixture_badge();
}

__declspec(dllexport) int fixture_journal_path(int depth, wchar_t *path, DWORD capacity) {
    return fixture_badge_path(depth - 1, path, capacity);
}

__declspec(dllexport) int fixture_callback(int (*callback)(void *), void *data) {
    return callback(data);
}
#elif ROLE_late
__declspec(dllexport) int fixture_late(void) {
    return MARK;
}
#endif
