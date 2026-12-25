/** @file c_owned_payload.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Emit native lifetime helpers from an independently proven payload layout.
 */
#pragma once
#include "c_generation.h"

typedef struct c_owned_layout_t c_owned_layout_t;

/** @brief Ownership of one concrete C field, not its ordinary Goat type. */
typedef enum {
    C_OWNED_FIELD_UNKNOWN,
    C_OWNED_FIELD_PLAIN,
    C_OWNED_FIELD_BORROWED,
    C_OWNED_FIELD_SHARED_BLOCK,      /**< native_shared_t * */
    C_OWNED_FIELD_SHARED_STRING,     /**< native_string_t, only owner is owned. */
    C_OWNED_FIELD_NULLABLE_STRING,   /**< native_nullable_string_t, guarded owner. */
    C_OWNED_FIELD_EXCLUSIVE_BUFFER,  /**< Original context pointer, no header. */
    C_OWNED_FIELD_EXCLUSIVE_STRING,  /**< goat_native_string_buffer_v2_t */
    C_OWNED_FIELD_INLINE,            /**< Nested by-value payload. */
    C_OWNED_FIELD_EXCLUSIVE_PAYLOAD, /**< Pointer to a nested headerless payload. */
} c_owned_field_kind_t;

/** @brief A named existing C member; names are backend-owned identifiers. */
typedef struct {
    string_view_t name;
    c_owned_field_kind_t kind;
    const c_owned_layout_t *nested; /**< Only for inline or exclusive nested payloads. */
} c_owned_field_t;

/** @brief Borrowed complete description of an already declared mutable C struct.
 * All fields which can own storage must be listed exactly once. Plain and borrowed
 * fields do not need destruction. Distinct exclusive fields cannot alias the same
 * allocation; each shared field owns a separate acquired reference. Shared pointers can name blocks
 * with their own callbacks without introducing a recursive by-value layout.
 */
struct c_owned_layout_t {
    string_view_t type_name;
    const c_owned_field_t *fields;
    size_t field_count;
    bool proven;
};

/** @brief Proven owning representation of the root payload, not an inferred default. */
typedef enum {
    C_OWNED_PAYLOAD_UNKNOWN,
    C_OWNED_PAYLOAD_EXCLUSIVE,
    C_OWNED_PAYLOAD_SHARED,
} c_owned_payload_kind_t;

/** @brief Transactional C fragment; source is owned only on success. */
typedef struct {
    c_generation_status_t status;
    string_value_t source;
    bool has_destroy;
} c_owned_payload_result_t;

/** @brief Emits prefix_allocate, prefix_release and, if needed, prefix_destroy.
 * Caller has already declared the layout's concrete struct(s) and included native_runtime.h.
 * Shared allocation takes a native_shared_t ** owner and payload ** out; exclusive
 * allocation takes only payload ** out. Both initialize the payload with a zero
 * aggregate, publishing distinct caller-owned output cells only on success.
 * Shared release takes the original
 * header; exclusive release takes the original payload pointer.
 * Unknown, inconsistent or excessively nested plans fail without partial source.
 * This emitter does not infer ownership, permit native admission, or access VM objects.
 */
c_owned_payload_result_t c_generate_owned_payload(const c_owned_layout_t *layout,
                                                  string_view_t prefix,
                                                  c_owned_payload_kind_t kind);
