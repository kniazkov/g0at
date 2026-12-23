/** @file module_resource_path.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Portable path components shared by resource discovery and ZIP validation.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define GOAT_RESOURCE_PREFIX "resources/"
#define GOAT_RESOURCE_PREFIX_SIZE (sizeof(GOAT_RESOURCE_PREFIX) - 1)

/* ZIP uniqueness folds ASCII only; lookup below deliberately does not. */
static inline unsigned char goat_resource_fold(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 'a' - 'A') : c;
}

static inline bool goat_resource_component(const char *p, size_t n) {
    if (!n || p[n - 1] == '.' || p[n - 1] == ' ')
        return false;
    char stem[5] = {0};
    size_t i = 0;
    for (; i < n && i < sizeof(stem) && p[i] != '.'; i++)
        stem[i] = (char)goat_resource_fold((unsigned char)p[i]);
    if (i < sizeof(stem)
        && (!strcmp(stem, "con") || !strcmp(stem, "prn") || !strcmp(stem, "aux")
            || !strcmp(stem, "nul")
            || ((!strncmp(stem, "com", 3) || !strncmp(stem, "lpt", 3)) && i == 4 && stem[3] >= '0'
                && stem[3] <= '9')))
        return false;
    for (i = 0; i < n; i++)
        if ((unsigned char)p[i] < 32 || p[i] == 127 || strchr("/\\:<>\"|?*", p[i]))
            return false;
    return true;
}

/** Checks path syntax and length, not UTF-8 encoding or filesystem existence. */
static inline bool goat_resource_path(const char *p, size_t length) {
    if (!p || !length || length > 65535 - GOAT_RESOURCE_PREFIX_SIZE)
        return false;
    size_t start = 0;
    for (size_t i = 0; i <= length; ++i) {
        if (i == length || p[i] == '/') {
            if (!goat_resource_component(p + start, i - start))
                return false;
            start = i + 1;
        }
    }
    return true;
}

#define GOAT_EXTENSION_PREFIX "extensions/"
#define GOAT_EXTENSION_PREFIX_SIZE (sizeof(GOAT_EXTENSION_PREFIX) - 1)

/** Strict three-component file name. Profile and group identity are subsequently
 * matched against validated metadata; this alone does not authorize a file. */
static inline bool goat_extension_archive_path(const char *p, size_t length) {
    if (!p || length <= GOAT_EXTENSION_PREFIX_SIZE || length >= 65535
        || memcmp(p, GOAT_EXTENSION_PREFIX, GOAT_EXTENSION_PREFIX_SIZE))
        return false;
    size_t start = GOAT_EXTENSION_PREFIX_SIZE, components = 0;
    for (size_t i = start; i <= length; ++i) {
        if (i == length || p[i] == '/') {
            if (!goat_resource_component(p + start, i - start))
                return false;
            ++components;
            start = i + 1;
        }
    }
    return components == 3;
}
