/** @file native_mode.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native execution policy shared by the CLI and independent VMs.
 */
#pragma once

/** Optional whole-function native execution. */
typedef enum {
    NATIVE_OFF,
    NATIVE_AUTO,
    NATIVE_REQUIRED
} native_execution_mode_t;
