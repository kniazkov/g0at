/** @file native_abi.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Version 2 native boundary, independent of VM objects and analysis storage.
 */
#pragma once
/* ABI declarations begin. */
#ifndef GOAT_NATIVE_ABI_V2_H
#    define GOAT_NATIVE_ABI_V2_H
#    include "native_types.h"

#    include <stddef.h>
#    include <stdint.h>

#    ifdef _WIN32
#        define GOAT_NATIVE_CALL __cdecl
#        ifdef GOAT_NATIVE_BUILD
#            define GOAT_NATIVE_API __declspec(dllexport)
#        else
#            define GOAT_NATIVE_API
#        endif
#    else
#        define GOAT_NATIVE_CALL
#        define GOAT_NATIVE_API
#    endif

enum {
    GOAT_NATIVE_ABI_VERSION = 2,
    GOAT_NATIVE_INVALID = 0,
    GOAT_NATIVE_I64 = 1,
    GOAT_NATIVE_F64 = 2,
    GOAT_NATIVE_STRING = 3,
    GOAT_NATIVE_BOOL = 4,
    GOAT_NATIVE_CHAR = 5,
    GOAT_NATIVE_NULL = 6,           ///< Null slot or status-only result. Payload must be zero.
    GOAT_NATIVE_NUMERIC_RESULT = 7, ///< Entry return contract only; value slots remain I64/F64.
    /** @brief Nullable entry contracts, never actual value-slot tags. */
    GOAT_NATIVE_NULLABLE_I64 = 8,
    GOAT_NATIVE_NULLABLE_F64 = 9,
    GOAT_NATIVE_NULLABLE_NUMERIC = 10,
    GOAT_NATIVE_NULLABLE_BOOL = 11,
    GOAT_NATIVE_NULLABLE_CHAR = 12,
    GOAT_NATIVE_NULLABLE_STRING = 13
};

/** @brief True for one of the six nullable parameter/result contracts. */
static inline bool goat_native_contract_nullable(uint32_t contract) {
    return contract >= GOAT_NATIVE_NULLABLE_I64 && contract <= GOAT_NATIVE_NULLABLE_STRING;
}

/** @brief Checks a concrete slot tag against an entry contract, without reading any payload.
 * Contract tags are never valid slot tags, even if two contract tags are equal.
 */
static inline bool goat_native_contract_accepts(uint32_t contract, uint32_t tag) {
    if (tag < GOAT_NATIVE_I64 || tag > GOAT_NATIVE_NULL)
        return false;
    if (goat_native_contract_nullable(contract) && tag == GOAT_NATIVE_NULL)
        return true;
    switch (contract) {
        case GOAT_NATIVE_NUMERIC_RESULT:
        case GOAT_NATIVE_NULLABLE_NUMERIC:
            return tag == GOAT_NATIVE_I64 || tag == GOAT_NATIVE_F64;
        case GOAT_NATIVE_NULLABLE_I64:
            return tag == GOAT_NATIVE_I64;
        case GOAT_NATIVE_NULLABLE_F64:
            return tag == GOAT_NATIVE_F64;
        case GOAT_NATIVE_NULLABLE_BOOL:
            return tag == GOAT_NATIVE_BOOL;
        case GOAT_NATIVE_NULLABLE_CHAR:
            return tag == GOAT_NATIVE_CHAR;
        case GOAT_NATIVE_NULLABLE_STRING:
            return tag == GOAT_NATIVE_STRING;
        default:
            return tag == contract;
    }
}

enum {
    GOAT_NATIVE_OK = 0,
    GOAT_NATIVE_TYPE_MISMATCH = 1,
    GOAT_NATIVE_BAD_REQUEST = 2,
    GOAT_NATIVE_ABI_MISMATCH = 3,
    GOAT_NATIVE_RESOURCE_LIMIT = 4,
    GOAT_NATIVE_EXTERNAL_ERROR = 5,
    GOAT_NATIVE_HOST_EXCEPTION = 6,
    GOAT_NATIVE_STOPPED = 8,
    /** @brief Terminal language exception; no result or VM replay. Older hosts fail closed. */
    GOAT_NATIVE_DIVISION_BY_ZERO = 9
};

enum {
    GOAT_NATIVE_PURE = 1,
    GOAT_NATIVE_POLL_STOP = 2
};

#    ifdef __cplusplus
extern "C" {
#    endif

/** @brief Borrowed, immutable sequence of the Unicode scalar values.
 * length counts scalars, not bytes or grapheme clusters, and excludes any terminator.
 * The first length units are readable; no trailing NUL is required. Embedded zero units
 * are allowed. data may be NULL only when length is zero. A view never owns storage and
 * must not be passed to deallocate. Its lifetime is bounded by the backing storage and
 * the outer native call. Substring views may point into the middle of another string.
 * Elements are fixed-width char32_t on every supported target.
 */
typedef struct goat_native_string_view_v2_t {
    const gchar_t *data; ///< Borrowed code units; NULL is valid for an empty view.
    size_t length;       ///< Number of readable code units.
} goat_native_string_view_v2_t;

/** @brief Mutable string storage allocated through the current native context.
 * The zero-initialized value is an empty buffer with no allocation. Otherwise data is
 * the original pointer returned by goat_native_allocate for at least capacity + 1
 * gchar_t units, length <= capacity, and data[length] is zero. capacity excludes the
 * terminator; embedded zeros are allowed and length remains authoritative. Check
 * capacity + 1 and its byte-size multiplication for overflow before allocation.
 * Only the owning buffer may mutate or individually deallocate the block, using the
 * same context. Struct copies do not create new owners. Views borrow its storage and
 * become invalid when it is released or replaced. After individual release reset all
 * fields to zero. Outstanding storage is reclaimed by the outer call's bulk cleanup;
 * the interpreter must consume/copy any result before that cleanup. No VM object or
 * reference-counted ownership crosses this boundary.
 */
typedef struct goat_native_string_buffer_v2_t {
    gchar_t *data;   ///< Context allocation, or NULL when length and capacity are zero.
    size_t length;   ///< Number of used code units, excluding the trailing zero.
    size_t capacity; ///< Number of available code units, excluding the trailing zero.
} goat_native_string_buffer_v2_t;

typedef struct goat_native_value_v2_t {
    uint32_t type;
    uint32_t reserved;

    union {
        int64_t integer;
        double real;
        uint32_t boolean;   ///< Canonical 0 or 1; other encodings are invalid.
        uint32_t character; ///< Full uint32_t Goat character value, without Unicode normalization.
        /** @brief Borrowed descriptor and code units, valid until the outer call ends.
         * NULL descriptors are invalid; an empty view may have NULL data. Both descriptor
         * and payload can belong to an argument or the invocation context. The host copies
         * results before releasing arguments or bulk-clearing context memory. Using a
         * pointer preserves the existing numeric value layout on supported platforms.
         */
        const goat_native_string_view_v2_t *string;
    } value;
} goat_native_value_v2_t;

/** @brief Validates the shape of a concrete slot supplied by a trusted native provider.
 * Borrowed string storage must be readable for its declared lifetime; no pointer ownership
 * is inferred here. Null always has a canonical zero wire payload, independent of the
 * inactive value field of a local nullable wrapper.
 */
static inline bool goat_native_value_valid(const goat_native_value_v2_t *value) {
    if (!value || value->reserved)
        return false;
    switch (value->type) {
        case GOAT_NATIVE_I64:
        case GOAT_NATIVE_F64:
        case GOAT_NATIVE_CHAR:
            return true;
        case GOAT_NATIVE_NULL:
            return value->value.integer == 0;
        case GOAT_NATIVE_BOOL:
            return value->value.boolean <= 1;
        case GOAT_NATIVE_STRING:
            return value->value.string
                   && (value->value.string->data || !value->value.string->length)
                   && value->value.string->length <= SIZE_MAX / sizeof(gchar_t) - 1;
        default:
            return false;
    }
}

/** @brief Interpreter service table. Append future services after this memory prefix.
 * struct_size is the size supplied by the host; consumers check the prefix they use.
 * Callback code executes in the host, never in the generated module.
 * allocate returns fundamentally aligned, uninitialized storage; zero size reserves
 * a distinct live block. OOM and size overflow are fatal, never a NULL return.
 * deallocate(NULL) is harmless. Other pointers must be live blocks from this context.
 * Only the outer context owner bulk-clears memory, after consuming results, on success
 * and on failure. Callees may individually release their own temporaries.
 */
typedef struct goat_native_services_v2_t {
    uint32_t struct_size;
#    define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises)     \
        result(GOAT_NATIVE_CALL *field) args;
#    include "native_services.def"
#    undef GOAT_SERVICE
    uint32_t(GOAT_NATIVE_CALL *poll_stop)(void *state);
} goat_native_services_v2_t;

/** @brief Borrowed host context. State is opaque to native code and thread-confined.
 * Independent outer calls have independent states, including reentrant calls.
 * Nested generated calls share the same context. Neither state nor allocated pointers
 * may outlive the outer call. The immutable service table may be shared by all threads.
 */
typedef struct goat_native_context_v2_t {
    const goat_native_services_v2_t *services;
    void *state;
} goat_native_context_v2_t;

/** @brief Size of the required memory-service prefix, independent of future additions. */
#    define GOAT_NATIVE_MEMORY_SERVICES_SIZE                                                       \
        (offsetof(goat_native_services_v2_t, deallocate_all)                                       \
         + sizeof(((goat_native_services_v2_t *)0)->deallocate_all))

/** @brief Required table prefix for Unicode string operations. */
#    define GOAT_NATIVE_STRING_SERVICES_SIZE                                                       \
        (offsetof(goat_native_services_v2_t, string_to_lower)                                      \
         + sizeof(((goat_native_services_v2_t *)0)->string_to_lower))

/** @brief Optional termination callback prefix; old consumers remain compatible. */
#    define GOAT_NATIVE_EXIT_SERVICES_SIZE                                                         \
        (offsetof(goat_native_services_v2_t, request_exit)                                         \
         + sizeof(((goat_native_services_v2_t *)0)->request_exit))

#    define GOAT_NATIVE_FRAME_SERVICES_SIZE                                                        \
        (offsetof(goat_native_services_v2_t, report_frame)                                         \
         + sizeof(((goat_native_services_v2_t *)0)->report_frame))

static inline void goat_native_report_frame(const goat_native_context_v2_t *context,
                                            uint32_t function_id) {
    if (context && context->services
        && context->services->struct_size >= GOAT_NATIVE_FRAME_SERVICES_SIZE
        && context->services->report_frame)
        context->services->report_frame(context->state, function_id);
}

#    define GOAT_NATIVE_EFFECT_SERVICES_SIZE                                                       \
        (offsetof(goat_native_services_v2_t, begin_effect)                                         \
         + sizeof(((goat_native_services_v2_t *)0)->begin_effect))

#    define GOAT_NATIVE_PRINTLN_INT_SERVICES_SIZE                                                  \
        (offsetof(goat_native_services_v2_t, println_int)                                          \
         + sizeof(((goat_native_services_v2_t *)0)->println_int))

/** Check the optional tail before entering a specialization that needs it. */
static inline int goat_native_has_println_int(const goat_native_context_v2_t *context) {
    return context && context->services
           && context->services->struct_size >= GOAT_NATIVE_PRINTLN_INT_SERVICES_SIZE
           && context->services->println_int;
}

/** Optional output service. Propagate failure immediately, including after a partial write. */
static inline uint32_t goat_native_println_int(const goat_native_context_v2_t *context,
                                               int64_t value) {
    if (!goat_native_has_println_int(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    return context->services->println_int(context->state, value);
}

/** Propagate any failure before performing the observable action. */
static inline uint32_t goat_native_begin_effect(const goat_native_context_v2_t *context) {
    if (!context || !context->services
        || context->services->struct_size < GOAT_NATIVE_EFFECT_SERVICES_SIZE
        || !context->services->begin_effect)
        return GOAT_NATIVE_ABI_MISMATCH;
    return context->services->begin_effect(context->state);
}

/** @brief Requests shared host termination, never a private C/OS exit. */
static inline uint32_t goat_native_request_exit(const goat_native_context_v2_t *context,
                                                uint32_t count,
                                                uint32_t type,
                                                int64_t code) {
    if (!context || !context->services
        || context->services->struct_size < GOAT_NATIVE_EXIT_SERVICES_SIZE
        || !context->services->request_exit)
        return GOAT_NATIVE_ABI_MISMATCH;
    return context->services->request_exit(context->state, count, type, code);
}

/** Append-only, so legacy process-wide hosts can omit the checkpoint. */
static inline uint32_t goat_native_poll_stop(const goat_native_context_v2_t *context) {
    if (!context || !context->services
        || context->services->struct_size < offsetof(goat_native_services_v2_t, poll_stop)
                                                + sizeof(context->services->poll_stop)
        || !context->services->poll_stop)
        return GOAT_NATIVE_OK;
    return context->services->poll_stop(context->state);
}

/** @brief Checks the memory-service prefix before entering a generated module. */
static inline int goat_native_has_memory_services(const goat_native_context_v2_t *context) {
    if (!context || !context->services
        || context->services->struct_size < GOAT_NATIVE_MEMORY_SERVICES_SIZE)
        return 0;
#    define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises)     \
        if (required && !context->services->field)                                                 \
            return 0;
#    include "native_services.def"
#    undef GOAT_SERVICE
    return 1;
}

/** @brief Dispatches allocation to the interpreter; contains no allocation implementation. */
static inline void *goat_native_allocate(const goat_native_context_v2_t *context, size_t size) {
    return context->services->allocate(context->state, size);
}

/** @brief Dispatches individual release to the interpreter. */
static inline void goat_native_deallocate(const goat_native_context_v2_t *context, void *pointer) {
    context->services->deallocate(context->state, pointer);
}

/** @brief Dispatches bulk cleanup; only the outer context owner may invoke it. */
static inline void goat_native_deallocate_all(const goat_native_context_v2_t *context) {
    context->services->deallocate_all(context->state);
}

/** @brief Receives every actual value in source order, without formal null padding.
 * Context comes first. Only GOAT_NATIVE_OK publishes a value through the last parameter.
 * Arguments and their borrowed string storage remain alive until invoke returns.
 * Typed formal parameters are checked separately; assignments never modify this snapshot.
 * Unsupported values must select the shared runtime before adapter entry, not be dropped.
 */
typedef uint32_t(GOAT_NATIVE_CALL *goat_native_adapter_v2_t)(
    const goat_native_context_v2_t *context,
    uint32_t version,
    uint32_t argument_count,
    const goat_native_value_v2_t *arguments,
    goat_native_value_v2_t *result);

typedef struct goat_native_entry_v2_t {
    uint64_t specialization_id;
    uint64_t function_id;
    uint32_t parameter_count;
    uint32_t return_type;
    const uint32_t *parameter_types;
    goat_native_adapter_v2_t invoke;
    const char *binding_name;
    uint32_t flags;
} goat_native_entry_v2_t;

typedef struct goat_native_module_v2_t {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t value_size;
    uint32_t value_alignment;
    uint32_t entry_size;
    uint32_t pointer_size;
    uint32_t entry_count;
    const goat_native_entry_v2_t *entries;
} goat_native_module_v2_t;

typedef const goat_native_module_v2_t *(GOAT_NATIVE_CALL *goat_native_query_v2_t)(uint32_t version);
GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL
goat_native_query_v2(uint32_t version);
#    ifdef __cplusplus
}
#    endif
#endif
/* ABI declarations end. */
