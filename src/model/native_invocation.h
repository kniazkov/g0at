/** @file native_invocation.h
 * @copyright 2026 Ivan Kniazkov
 * @brief State shared by services throughout one outer native invocation.
 */
#pragma once

#include "exit_request.h"
#include "native_frames.h"

#include <stdatomic.h>

/** Borrow only native resource state from the process-owned stdout root. */
typedef struct native_output_t {
    struct resource_control_t *control;
    const struct byte_stream_backend_t *backend;
    bool (*println_int)(struct native_output_t *output, int64_t value);
    int status;
    bool failed;
} native_output_t;

typedef struct {
    exit_request_t exit_request;
    const atomic_uint *vm_stop; /**< Owning VM remains alive for this native invocation. */
    native_frames_t frames;
    native_output_t output;
    bool effect_started;
} native_invocation_t;

static inline bool native_vm_stopping(const native_invocation_t *call) {
    return call->vm_stop && atomic_load(call->vm_stop);
}

static inline bool native_stop_observed(const native_invocation_t *call) {
    return call->exit_request.accepted || native_vm_stopping(call);
}

/** Mark before the first observable action, including a potentially partial write. */
static inline void native_begin_effect(native_invocation_t *call) {
    call->effect_started = true;
}

static inline bool native_service_failed(const native_invocation_t *call) {
    return call->output.failed || call->exit_request.accepted
           || call->exit_request.error != EXIT_REQUEST_NONE;
}

/** Never retry or overwrite a deferred exception with another output operation. */
static inline bool native_println_int(native_invocation_t *call, int64_t value) {
    if (native_service_failed(call))
        return false;
    native_begin_effect(call);
    call->output.failed = !call->output.println_int(&call->output, value);
    return !call->output.failed;
}

/** Additional runtime veto. The adapter status and purity proof are still required. */
static inline bool native_replay_allowed(const native_invocation_t *call) {
    return !call->effect_started && !native_service_failed(call) && !native_stop_observed(call);
}
