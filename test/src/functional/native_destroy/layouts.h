/** @file layouts.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Explicit concrete C ownership fixture layouts, independent of Goat object lowering.
 */
#pragma once
#include "goat/native_runtime.h"

/* These are explicit native fixture layouts, not a new Goat object representation. */
typedef struct {
    gchar_t g_data[3];
} g_leaf;

typedef struct {
    native_shared_t *g_child;
} g_inner;

typedef struct {
    int g_plain;
    native_shared_t *g_borrow;
    native_shared_t *g_first;
    native_string_t g_view;
    native_nullable_string_t g_optional;
    void *g_raw;
    goat_native_string_buffer_v2_t g_buffer;
    g_inner g_inline;
    g_inner *g_exclusive;
} g_record;

typedef struct {
    native_shared_t *g_next;
    native_shared_t *g_leaf;
    g_leaf *g_extra;
} g_cycle;
