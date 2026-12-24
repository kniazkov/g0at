/** @file module_extension_sentinel.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Test-only marker if any native extension library is actually loaded.
 */
#include <stdio.h>
#include <stdlib.h>

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void loaded(void) {
    const char *path = getenv("GOAT_EXTENSION_SENTINEL");
    if (path) {
        FILE *file = fopen(path, "wb");
        if (file) {
            fputs("extension loaded", file);
            fclose(file);
        }
    }
}
#endif
