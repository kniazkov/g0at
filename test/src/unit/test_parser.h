/**
 * @file test_parser.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Checks bracket matching, function call syntax and exception parsing.
 */

#pragma once

#include <stdbool.h>

/**
 * @brief Tests parsing of brackets with one level of nesting.
 * @return True if the test passes, false otherwise.
 */
bool test_brackets_one_level_nesting();

/**
 * @brief Tests parsing of brackets with two levels of nesting.
 * @return True if the test passes, false otherwise.
 */
bool test_brackets_two_levels_nesting();

/**
 * @brief Tests the case when the bracket is not closed.
 * @return True if the test passes, false otherwise.
 */
bool test_unclosed_bracket();

/**
 * @brief Tests the case when an opening bracket is missing.
 * @return True if the test passes, false otherwise.
 */
bool test_missing_opening_bracket();

/**
 * @brief Tests the case when the closing bracket does not match the opening bracket.
 * @return True if the test passes, false otherwise.
 */
bool test_closing_bracket_does_not_match_opening();

/**
 * @brief Tests parsing function calls.
 * @return True if the test passes, false otherwise.
 */
bool test_parsing_function_calls();

/** @brief Tests exception syntax and catch-local binding. */
bool test_exception_parser(void);
bool test_catch_binding(void);
