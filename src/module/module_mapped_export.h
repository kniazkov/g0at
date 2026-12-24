/** @file module_mapped_export.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal ordinary export address and extent in a qualified image.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t offset, extent;
} goat_mapped_export;
