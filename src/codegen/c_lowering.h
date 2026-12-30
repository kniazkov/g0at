/** @file c_lowering.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Minimal numeric C lowering shared by node virtual methods.
 */
#pragma once

#include "c_generation.h"
#include "goat/unicode.h"

/** @brief Propagate failure before reading output. Zero denotes an operation in the current frame.
 */
void c_emit_status_check(source_builder_t *prelude,
                         const c_generation_context_t *context,
                         size_t callee_id);

/** @brief Hoist one zero-initialized owning slot, and register its exact epilogue drop. */
void c_emit_owned_slot(c_generation_context_t *context,
                       source_builder_t *builder,
                       size_t indent,
                       c_value_type_t type,
                       const gchar_t *name);
/** @brief Register an owning temporary (not a local or formal assignment cell). */
void c_emit_temp_slot(c_generation_context_t *context,
                      source_builder_t *builder,
                      size_t indent,
                      c_value_type_t type,
                      const gchar_t *name);
/** @brief Mark the start of a full expression's owning temporary sites. */
size_t c_temp_mark(const c_generation_context_t *context);
/** @brief Release sites created by a completed, consumed full expression. */
void c_emit_temp_cleanup(source_builder_t *builder,
                         const c_generation_context_t *context,
                         size_t indent,
                         size_t mark);
/** @brief Release only the temporary sites in a previously delimited range. */
void c_emit_temp_cleanup_range(source_builder_t *builder,
                               const c_generation_context_t *context,
                               size_t indent,
                               size_t mark,
                               size_t end);
/** @brief Declare an output slot and clear its old result immediately before a repeated producer.
 */
void c_emit_output_slot(c_generation_context_t *context,
                        source_builder_t *builder,
                        size_t indent,
                        c_value_type_t type,
                        const gchar_t *name);
/** @brief Propagate status at the given statement indentation. */
void c_emit_status_check_at(source_builder_t *builder,
                            const c_generation_context_t *context,
                            size_t indent,
                            size_t callee_id);
/** @brief Whether a typed slot can carry an owned string reference. */
bool c_is_owned_string(c_value_type_t type);
/** @brief Publish one owned string result, moving a producer/call temporary or acquiring an alias.
 * Target is a distinct, zero or owned output cell when reuse is set. The expression prelude must
 * already have run; failure is terminal and leaves the target untouched.
 */
bool c_emit_string_transfer(source_builder_t *builder,
                            const c_generation_context_t *context,
                            size_t indent,
                            c_value_type_t result,
                            const c_generated_expression_t *expression,
                            const gchar_t *target,
                            bool reuse);

const gchar_t *c_type_name(c_value_type_t type);
/** @brief Wraps an expression in its exact tag; numeric expressions are already tagged. */
string_value_t c_wrap_numeric(c_value_type_t type, const gchar_t *expression);
/** @brief Wrap a proved expression for a typed nullable argument or result. */
string_value_t
c_wrap_nullable(c_value_type_t result, c_value_type_t actual, const gchar_t *expression);
/** @brief Stable suffix used by the matching runtime box/unbox helpers. */
const gchar_t *c_nullable_suffix(c_value_type_t type);

c_generated_expression_t
c_integer_literal(const node_t *node, c_generation_context_t *context, int64_t value);
c_generated_expression_t
c_char_literal(const node_t *node, c_generation_context_t *context, uint32_t value);
c_generated_expression_t
c_real_literal(const node_t *node, c_generation_context_t *context, double value);
/** @brief Implements node_vtbl_t::generate_indented_c_code for a complete function. */
bool c_emit_function(const node_t *node,
                     c_generation_context_t *context,
                     source_builder_t *builder,
                     size_t indent);
/** @brief Implements node_vtbl_t::generate_indented_c_code for a statement sequence. */
bool c_emit_body(const node_t *node,
                 c_generation_context_t *context,
                 source_builder_t *builder,
                 size_t indent);
/** @brief Implements node_vtbl_t::generate_indented_c_code for a numeric return. */
bool c_emit_return(const node_t *node,
                   c_generation_context_t *context,
                   source_builder_t *builder,
                   size_t indent);

/** @brief Includes the native support library once per module. */
void c_emit_headers(source_builder_t *builder, unsigned helpers);
/** @brief Internal transactional definition without headers or prototypes. */
c_generation_result_t c_generate_definition(const function_summary_t *summary,
                                            string_view_t name,
                                            const c_generation_callee_t *callees);
