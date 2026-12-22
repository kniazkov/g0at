/** @file frozen_extension_v1.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Revision 1 fixture. Never update it to match a later SDK.
 *
 * Intentionally stand-alone: including the live headers could hide layout drift.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#    define FROZEN_CALL __cdecl
#    define FROZEN_EXPORT __declspec(dllexport)
#else
#    define FROZEN_CALL
#    define FROZEN_EXPORT __attribute__((visibility("default")))
#endif

typedef struct goat_extension_call_v1 frozen_call;

typedef struct frozen_api {
    uint32_t struct_size;
    uint32_t api_revision;
    uint32_t(FROZEN_CALL *argc)(frozen_call *);
    void *(FROZEN_CALL *state)(frozen_call *);
} frozen_api;

typedef struct frozen_state {
    size_t size;
    size_t alignment;
} frozen_state;

typedef struct frozen_descriptor {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t min_api_revision;
    uint32_t min_api_size;
    frozen_state state;
    uint32_t(FROZEN_CALL *init)(void *);
    void(FROZEN_CALL *dispose)(void *);
} frozen_descriptor;

typedef uint32_t(FROZEN_CALL *frozen_entry)(const frozen_api *, frozen_call *);
