/** @file standard_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Process-owned standard byte streams.
 */
#pragma once
#include "lib/files/file_backend.h"
#include "native_invocation.h"
#include "stream.h"

/** Borrow the process's unique stream for this channel under the model lock. */
object_t *get_standard_stream(process_t *process, standard_channel_t channel);

/** Snapshot native stdout under the model lock and publish errors only after resuming. */
void bind_native_output(process_t *process, native_output_t *output);
void publish_native_service_error(thread_t *thread, const native_invocation_t *call);

/** Write an already converted value and flush under one stdout lease. */
operation_result_t print_standard_output(thread_t *thread, string_view_t value, bool newline);
/** Host startup diagnostic using the child's stderr. Requires the model lock.
 * Never falls back to stdout or the OS stderr when a configured sink fails. */
operation_result_t print_standard_error(thread_t *thread, string_view_t value, bool newline);

/** Read one UTF-8 line from the shared channel, or null at EOF. */
operation_result_t read_standard_input(thread_t *thread);

/** Flush an open stdout outside the model lock. Release it before waiting on stdin. */
int flush_before_input(resource_control_t *output);

/** Only access this state under the source lease. Other streams return NULL. */
bool *standard_input_pending_lf(const byte_stream_backend_t *backend, void *payload);
