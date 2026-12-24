/** @file journal.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Extension fixture exporting the public v1 descriptor and a test entry.
 */
#include "goat/extension.h"

extern uint32_t badge_next(void);

GOAT_EXTENSION_V1(.state = GOAT_STATE(uint32_t));

GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL journal_next(const goat_extension_api_v1 *api,
                                                          goat_extension_call_v1 *call) {
    // The test host's writable destination stays host-owned and is never retained.
    if (api->argc(call) != 1)
        return GOAT_EXT_INVALID_ARGUMENT;
    uint32_t *destination = api->state(call);
    if (destination == NULL)
        return GOAT_EXT_INVALID_ARGUMENT;
    *destination = 1000u * MARKER + badge_next();
    return GOAT_EXT_OK;
}

#ifdef GOAT_TEST_IFUNC
/* Merely looking up an IFUNC with dlsym would execute this resolver.
 * The checked export lookup must reject this symbol without changing the
 * exported marker. It is deliberately never referenced by the extension. */
GOAT_MODULE_EXPORT uint32_t journal_resolver_count = 17;

static uint32_t indirect_impl(void) {
    return 7;
}

static uint32_t (*indirect_resolver(void))(void) {
    ++journal_resolver_count;
    return indirect_impl;
}

GOAT_MODULE_EXPORT uint32_t journal_indirect(void) __attribute__((ifunc("indirect_resolver")));
#endif
