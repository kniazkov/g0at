/** @file native_trace.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Resolve native unwind records against the active bytecode image.
 */
#pragma once
#include "exception.h"
#include "native_frames.h"
#include "vm/bytecode.h"

/** The host supplies the outer entry exactly once, even without an active image. */
const exception_trace_t *resolve_native_trace(context_t *caller,
                                              native_trace_entry_t outer,
                                              const bytecode_t *code,
                                              const native_frames_t *frames);
