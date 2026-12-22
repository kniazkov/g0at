/** @file exit_request.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Exit validation shared by bytecode and native services.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    EXIT_REQUEST_NONE,
    EXIT_REQUEST_INVALID_ARGUMENT,
    EXIT_REQUEST_DURING_INITIALIZATION
} exit_request_error_t;

/** @brief Owned by one outer invocation. Contains no VM references. */
typedef struct {
    bool initializing;
    bool vm_local;
    bool accepted;
    uint8_t code;
    exit_request_error_t error;
} exit_request_t;

/** @brief Record a VM-local terminal result or preserve legacy process termination. */
void submit_exit_request(exit_request_t *request, bool single_integer, int64_t code);
