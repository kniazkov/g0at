/** @file standard_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Process-owned standard byte streams.
 */
#pragma once
#include "lib/files/file_backend.h"
#include "object.h"

/** Borrow the process's unique stream for this channel under the model lock. */
object_t *get_standard_stream(process_t *process, standard_channel_t channel);

/** Write an already converted value and flush under one stdout lease. */
operation_result_t print_standard_output(thread_t *thread, string_view_t value, bool newline);
