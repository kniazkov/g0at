/** @file module_extension_state_harness.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared host-only tests against actual SDK lifecycle fixtures.
 */
#pragma once
#include "module_extension_image.h"

typedef struct {
    goat_extension_image_receiver actual;
    void *gate; /**< Borrowed signal gate only while a test race is active. */
} fixture_state_receiver;

goat_extension_image_receiver fixture_state_wrapped_receiver(fixture_state_receiver *receiver);
const goat_extension_api_v1 *fixture_state_test_api(void);

typedef struct {
    void *(*enter)(goat_extension_code_use *);
    void (*leave)(void *);
    const void *(*lookup)(goat_extension_code_use *, const char *, bool, size_t *);
} fixture_state_platform;

void fixture_state_test(goat_extension_image *image,
                        fixture_state_receiver *receiver,
                        const fixture_state_platform *platform,
                        const char *key,
                        unsigned mode);
