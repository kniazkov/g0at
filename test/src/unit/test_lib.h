/**
 * @file test_lib.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Checks memory allocation, collections and string utilities.
 */

#pragma once

#include <stdbool.h>

/**
 * @brief Tests memory allocation, initialization, and deallocation.
 * @return `true` if all memory operations (allocation, initialization, deallocation) pass
 * successfully, `false` if any of the tests fail.
 */
bool test_memory_allocation();

/**
 * @brief Unit test for AVL tree implementation.
 * @return `true` if the test passes, `false` if any assertion fails.
 */
bool test_avl_tree();

/**
 * @brief Unit test covering the string builder.
 * @return `true` if the test passes, `false` if any assertion fails.
 */
bool test_string_builder();

/**
 * @brief Unit test covering the binary search algorithm.
 * @return `true` if the test passes, `false` if any assertion fails.
 */
bool test_binary_search();

/**
 * @brief Unit test covering real value to string transformation.
 * @return `true` if the test passes, `false` if any assertion fails.
 */
bool test_double_to_string();

/**
 * @brief Unit test covering string formatting.
 * @return `true` if the test passes, `false` if any assertion fails.
 */
bool test_format_string();

bool test_align_text();

bool test_allocation_alignment();
bool test_arena_alignment_and_growth();
bool test_binary_search_boundaries();
bool test_path_lifetime();
bool test_utf8_formatted_output();
bool test_utf8_file_io();
bool test_string_geometric_growth();
bool test_utf8_roundtrip();
bool test_utf8_invalid_sequences();

/** @brief Tests explicit scalar ranges and Unicode boundaries. */
bool test_unicode_strings(void);

/** Strict incremental text codecs. */
bool test_stream_codecs(void);
/** @brief Tests pinned simple/full/contextual casing. */
bool test_unicode_case(void);
/** @brief Tests UTF-32LE bytes and direct checked loading. */
bool test_unicode_binary(void);
