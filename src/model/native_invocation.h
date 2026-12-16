/** @file native_invocation.h
 * @copyright 2026 Ivan Kniazkov
 * @brief State shared by services throughout one outer native invocation.
 */
#pragma once

#include "exit_request.h"
#include "native_frames.h"

typedef struct {
    exit_request_t exit_request;
    native_frames_t frames;
    bool effect_started;
} native_invocation_t;

/** Mark before the first observable action, including a potentially partial write. */
static inline void native_begin_effect(native_invocation_t *call) {
    call->effect_started = true;
}

/** Additional runtime veto. The adapter status and purity proof are still required. */
static inline bool native_replay_allowed(const native_invocation_t *call) {
    return !call->effect_started && call->exit_request.error == EXIT_REQUEST_NONE;
}
