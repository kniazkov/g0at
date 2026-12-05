/** @file file_stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Managed owner of an independently opened binary file.
 */
#pragma once
#include "stream.h"

void initialize_file_stream_vtbl(const object_vtbl_t *prototype);
operation_result_t open_file_stream(object_t **args, uint16_t count, thread_t *thread);
