/** @file module_extension_state_fixture.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Private SDK lifecycle fixture protocol, not a Goat public call frame.
 */
#pragma once
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    _Alignas(64) uint32_t local;
} fixture_state;

typedef struct {
    uint32_t marker;
    atomic_uint init_count, dispose_count, shared_count;
    uint32_t init_status;
    void (*init_gate)(void *);
    void *gate_context;
} fixture_state_control;
