/** @file native_library_windows.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Explicit-path Windows loading and exact ABI query lookup.
 */
#include "lib/platform/windows_target.h"
#include "native_library.h"

#ifdef _WIN32
#    include "lib/files/file_system_internal.h"
#    include "lib/memory/allocate.h"

#    include <stdio.h>
#    include <string.h>
#    include <windows.h>

static char *last_error(void) {
    DWORD code = GetLastError();
    char message[512] = {0}, text[560];
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL,
                   code,
                   0,
                   message,
                   sizeof(message),
                   NULL);
    snprintf(text, sizeof(text), "Win32 error %lu: %s", (unsigned long)code, message);
    return copy_native_library_diagnostic(text);
}

void *open_native_library_handle(const char *path, char **diagnostic) {
    char *full = absolute_fs_path(path, NULL);
    wchar_t *absolute = full ? fs_wide(full) : NULL;
    FREE(full);
    if (!absolute) {
        *diagnostic = last_error();
        return NULL;
    }
    /* Bad DLL images can trigger a modal Windows error dialog in unattended
       hosts. Scope suppression to this thread and preserve the host's flags. */
    DWORD previous = GetThreadErrorMode();
    if (!SetThreadErrorMode(previous | SEM_FAILCRITICALERRORS, NULL)) {
        *diagnostic = last_error();
        FREE(absolute);
        return NULL;
    }
    HMODULE handle =
        LoadLibraryExW(absolute,
                       NULL,
                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    DWORD error = handle ? ERROR_SUCCESS : GetLastError();
    SetThreadErrorMode(previous, NULL);
    if (!handle) {
        SetLastError(error);
        *diagnostic = last_error();
    }
    FREE(absolute);
    return handle;
}

bool get_native_library_query(void *handle, goat_native_query_v2_t *query, char **diagnostic) {
    FARPROC address = GetProcAddress((HMODULE)handle, "goat_native_query_v2");
    if (!address) {
        *diagnostic = last_error();
        return false;
    }
    _Static_assert(sizeof(*query) == sizeof(address), "Windows function pointer representation");
    memcpy(query, &address, sizeof(*query));
    return true;
}

bool has_legacy_continuation_export(void *handle) {
    return GetProcAddress((HMODULE)handle, "goat_native_continuation_query") != NULL;
}

bool close_native_library_handle_checked(void *handle, char **diagnostic) {
    if (FreeLibrary((HMODULE)handle))
        return true;
    if (diagnostic)
        *diagnostic = last_error();
    return false;
}

void close_native_library_handle(void *handle) {
    (void)close_native_library_handle_checked(handle, NULL);
}

bool native_stack_has_headroom(void) {
    void *position = __builtin_frame_address(0);
    MEMORY_BASIC_INFORMATION information;
    if (!VirtualQuery(position, &information, sizeof(information)))
        return false;
    uintptr_t here = (uintptr_t)position, low = (uintptr_t)information.AllocationBase;
    return here >= low && here - low >= 512 * 1024;
}
#endif
