/** @file state.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent extension with aligned private state and lifecycle callbacks.
 */
#include "goat/extension.h"

typedef struct journal_state {
    _Alignas(16) uint32_t counter;
} journal_state;

static goat_extension_status_v1 GOAT_MODULE_CALL journal_init(void *data) {
    if (data == NULL)
        return GOAT_EXT_INVALID_ARGUMENT;
    ((journal_state *)data)->counter = 41;
    return GOAT_EXT_OK;
}

static void GOAT_MODULE_CALL journal_dispose(void *data) {
    ((journal_state *)data)->counter = 42;
}

GOAT_EXTENSION_V1(.state = GOAT_STATE(journal_state),
                  .init = journal_init,
                  .dispose = journal_dispose);
