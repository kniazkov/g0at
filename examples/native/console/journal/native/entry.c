/** @file entry.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Descriptor-only journal prototype; no VM services beyond ABI v1 are used.
 */
#include <goat/extension.h>

GOAT_EXTENSION_V1();

/** @brief Placeholder for the future journal line function, not a runnable example. */
GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_journal_line_v1(const goat_extension_api_v1 *api,
                                                                  goat_extension_call_v1 *call) {
    (void)api;
    (void)call;
    return GOAT_EXT_EXTERNAL_ERROR;
}

/** @brief Placeholder for the journal write function; no effect is actually attempted. */
GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_journal_write_v1(const goat_extension_api_v1 *api,
                                                                   goat_extension_call_v1 *call) {
    (void)api;
    (void)call;
    return GOAT_EXT_EXTERNAL_ERROR;
}

/** @brief Placeholder for the journal count function; no successful result yet. */
GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_journal_count_v1(const goat_extension_api_v1 *api,
                                                                   goat_extension_call_v1 *call) {
    (void)api;
    (void)call;
    return GOAT_EXT_EXTERNAL_ERROR;
}
