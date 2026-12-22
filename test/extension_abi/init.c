/** @file init.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent extension with an initializer and no state block.
 */
#include "goat/extension.h"

static goat_extension_status_v1 GOAT_MODULE_CALL init_without_state(void *data) {
    return data == NULL ? GOAT_EXT_OK : GOAT_EXT_INVALID_ARGUMENT;
}

GOAT_EXTENSION_V1(.init = init_without_state);
