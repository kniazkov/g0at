/** @file native_frames.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Call-local unwind records, independent of VM storage.
 */
#pragma once
#include <stdint.h>

enum {
    NATIVE_FRAME_LIMIT = 32
};

typedef struct {
    uint32_t count;
    uint32_t ids[NATIVE_FRAME_LIMIT];
} native_frames_t;

/** Keep the innermost entries when the chain exceeds the diagnostic budget. */
static inline void record_native_frame(native_frames_t *frames, uint32_t id) {
    if (id && frames->count < NATIVE_FRAME_LIMIT)
        frames->ids[frames->count++] = id;
}
