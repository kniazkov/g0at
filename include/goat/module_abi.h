/** @file module_abi.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Module ABI 2 adapters using the original fixed-width value and service layouts.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#    define GOAT_MODULE_CALL __cdecl
#    define GOAT_MODULE_EXPORT __declspec(dllexport)
#else
#    define GOAT_MODULE_CALL
#    define GOAT_MODULE_EXPORT __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
#    define GOAT_MODULE_ALIGN alignas(8)
#    define GOAT_MODULE_ASSERT static_assert
extern "C" {
#else
#    define GOAT_MODULE_ALIGN _Alignas(8)
#    define GOAT_MODULE_ASSERT _Static_assert
#endif

enum {
    GOAT_MODULE_ABI_VERSION = 2,
    GOAT_MODULE_NULL = 0,
    GOAT_MODULE_INTEGER = 1,
    GOAT_MODULE_REAL = 2,
    GOAT_MODULE_STRING = 3,
    GOAT_MODULE_BOOLEAN = 4,
    GOAT_MODULE_CHARACTER = 5,
    GOAT_MODULE_NUMERIC_RESULT = 6, ///< Result contract only; no new value-slot tag.
    /** @brief Nullable signature contracts; not valid value-slot tags. */
    GOAT_MODULE_NULLABLE_INTEGER = 7,
    GOAT_MODULE_NULLABLE_REAL = 8,
    GOAT_MODULE_NULLABLE_NUMERIC = 9,
    GOAT_MODULE_NULLABLE_BOOLEAN = 10,
    GOAT_MODULE_NULLABLE_CHARACTER = 11,
    GOAT_MODULE_NULLABLE_STRING = 12
};

/** @brief Matches a concrete value tag against a signature contract.
 * The nullable and numeric contract tags themselves are never value tags.
 */
static inline int goat_module_contract_accepts(uint32_t contract, uint32_t tag) {
    if (tag > GOAT_MODULE_CHARACTER)
        return 0;
    if (contract >= GOAT_MODULE_NULLABLE_INTEGER && contract <= GOAT_MODULE_NULLABLE_STRING
        && tag == GOAT_MODULE_NULL)
        return 1;
    switch (contract) {
        case GOAT_MODULE_NUMERIC_RESULT:
        case GOAT_MODULE_NULLABLE_NUMERIC:
            return tag == GOAT_MODULE_INTEGER || tag == GOAT_MODULE_REAL;
        case GOAT_MODULE_NULLABLE_INTEGER:
            return tag == GOAT_MODULE_INTEGER;
        case GOAT_MODULE_NULLABLE_REAL:
            return tag == GOAT_MODULE_REAL;
        case GOAT_MODULE_NULLABLE_BOOLEAN:
            return tag == GOAT_MODULE_BOOLEAN;
        case GOAT_MODULE_NULLABLE_CHARACTER:
            return tag == GOAT_MODULE_CHARACTER;
        case GOAT_MODULE_NULLABLE_STRING:
            return tag == GOAT_MODULE_STRING;
        default:
            return tag == contract;
    }
}

enum {
    GOAT_MODULE_SUCCESS = 0,
    GOAT_MODULE_TYPE_MISMATCH = 1,
    GOAT_MODULE_BAD_REQUEST = 2,
    GOAT_MODULE_ABI_MISMATCH = 3,
    GOAT_MODULE_RESOURCE_LIMIT = 4,
    GOAT_MODULE_EXTERNAL_ERROR = 5,
    GOAT_MODULE_HOST_EXCEPTION = 6,
    /** Pure adapter exhausted resources without observable effects. Host must
     * independently require a complete purity proof before replaying in the VM. */
    GOAT_MODULE_PURE_RETRY = 7,
    GOAT_MODULE_STOPPED = 8,
    /** @brief Terminal language exception; no result or VM replay. Older hosts fail closed. */
    GOAT_MODULE_DIVISION_BY_ZERO = 9
};

/** Borrowed Unicode scalars, no terminator required. All padding must be zero.
 * Storage lives through the outer call. Copy results before releasing context.
 */
typedef struct goat_module_string_v1 {
    GOAT_MODULE_ALIGN const uint32_t *data;
#if UINTPTR_MAX == UINT32_MAX
    uint32_t reserved;
#endif
    uint64_t length;
} goat_module_string_v1;

/** Fixed 16-byte scalar value. Pointer payloads are zero extended on x86/32. */
typedef struct goat_module_value_v1 {
    GOAT_MODULE_ALIGN uint32_t tag;
    uint32_t reserved;
    uint64_t payload;
} goat_module_value_v1;

/** Host-owned services. Native code must not substitute a private allocator.
 * allocate is fatal on overflow/OOM, never returns NULL; zero bytes creates a live
 * block. Only the outer owner bulk-releases after consuming the result. State is
 * opaque and call-confined. Character services use pinned Unicode 17.0.0.
 */
struct goat_module_import_table;

typedef struct goat_module_services_v1 {
    uint32_t struct_size;
    uint32_t reserved;
#define GOAT_SERVICE_MODULE
#define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises)         \
    result(GOAT_MODULE_CALL *field) args;
#include "native_services.def"
#undef GOAT_SERVICE
#undef GOAT_SERVICE_MODULE
    /** Optional invocation-local view; never access it without a size check. */
    const struct goat_module_import_table *imports;
    /** Must stay after imports to preserve the existing archive service layout. */
    uint32_t(GOAT_MODULE_CALL *poll_stop)(void *state);
} goat_module_services_v1;

typedef struct goat_module_context_v1 {
    const goat_module_services_v1 *services;
    void *state;
} goat_module_context_v1;

#define GOAT_MODULE_SERVICES_SIZE                                                                  \
    (offsetof(goat_module_services_v1, to_lower) + sizeof(((goat_module_services_v1 *)0)->to_lower))

/** Validate the mandatory prefix before any adapter runs. Never read optional slots. */
static inline int goat_module_has_required_services(const goat_module_services_v1 *services) {
    if (!services || services->struct_size < GOAT_MODULE_SERVICES_SIZE || services->reserved)
        return 0;
#define GOAT_SERVICE_MODULE
#define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises)         \
    if (required && !services->field)                                                              \
        return 0;
#include "native_services.def"
#undef GOAT_SERVICE
#undef GOAT_SERVICE_MODULE
    return 1;
}

#define GOAT_MODULE_EXIT_SERVICES_SIZE                                                             \
    (offsetof(goat_module_services_v1, request_exit)                                               \
     + sizeof(((goat_module_services_v1 *)0)->request_exit))

#define GOAT_MODULE_FRAME_SERVICES_SIZE                                                            \
    (offsetof(goat_module_services_v1, report_frame)                                               \
     + sizeof(((goat_module_services_v1 *)0)->report_frame))

static inline void goat_module_report_frame(const goat_module_context_v1 *context,
                                            uint32_t function_id) {
    if (context && context->services
        && context->services->struct_size >= GOAT_MODULE_FRAME_SERVICES_SIZE
        && context->services->report_frame)
        context->services->report_frame(context->state, function_id);
}

#define GOAT_MODULE_EFFECT_SERVICES_SIZE                                                           \
    (offsetof(goat_module_services_v1, begin_effect)                                               \
     + sizeof(((goat_module_services_v1 *)0)->begin_effect))

#define GOAT_MODULE_PRINTLN_INT_SERVICES_SIZE                                                      \
    (offsetof(goat_module_services_v1, println_int)                                                \
     + sizeof(((goat_module_services_v1 *)0)->println_int))

/** Check the optional tail before entering a specialization that needs it. */
static inline int goat_module_has_println_int(const goat_module_context_v1 *context) {
    return context && context->services
           && context->services->struct_size >= GOAT_MODULE_PRINTLN_INT_SERVICES_SIZE
           && context->services->println_int;
}

/** Optional output service. Propagate failure immediately, including after a partial write. */
static inline uint32_t goat_module_println_int(const goat_module_context_v1 *context,
                                               int64_t value) {
    if (!goat_module_has_println_int(context))
        return GOAT_MODULE_ABI_MISMATCH;
    return context->services->println_int(context->state, value);
}

/** Propagate any failure before performing the observable action. */
static inline uint32_t goat_module_begin_effect(const goat_module_context_v1 *context) {
    if (!context || !context->services
        || context->services->struct_size < GOAT_MODULE_EFFECT_SERVICES_SIZE
        || !context->services->begin_effect)
        return GOAT_MODULE_ABI_MISMATCH;
    return context->services->begin_effect(context->state);
}

/** @brief Optional host termination; reject old providers without reading past the prefix. */
static inline uint32_t goat_module_poll_stop(const goat_module_context_v1 *context) {
    if (!context || !context->services
        || context->services->struct_size
               < offsetof(goat_module_services_v1, poll_stop) + sizeof(context->services->poll_stop)
        || !context->services->poll_stop)
        return GOAT_MODULE_SUCCESS;
    return context->services->poll_stop(context->state);
}

static inline uint32_t goat_module_request_exit(const goat_module_context_v1 *context,
                                                uint32_t count,
                                                uint32_t type,
                                                int64_t code) {
    if (!context || !context->services
        || context->services->struct_size < GOAT_MODULE_EXIT_SERVICES_SIZE
        || !context->services->request_exit)
        return GOAT_MODULE_ABI_MISMATCH;
    return context->services->request_exit(context->state, count, type, code);
}

/** ABI 2 puts the context first. Publish the result only on success. */
typedef uint32_t(GOAT_MODULE_CALL *goat_module_adapter_v2)(const goat_module_context_v1 *context,
                                                           uint32_t abi_version,
                                                           uint32_t argument_count,
                                                           const goat_module_value_v1 *arguments,
                                                           goat_module_value_v1 *result);

/** Each slot carries the callee and its own import table. Tables and images
 * remain live for the complete outer invocation, never beyond its snapshot. */
typedef struct goat_module_import_table {
    goat_module_adapter_v2 adapter;
    size_t count;
    const struct goat_module_import_table *const *slots;
} goat_module_import_table;

#define GOAT_MODULE_IMPORT_SERVICES_SIZE                                                           \
    (offsetof(goat_module_services_v1, imports) + sizeof(((goat_module_services_v1 *)0)->imports))

static inline const goat_module_import_table *
goat_module_imports(const goat_module_context_v1 *context) {
    return context && context->services
                   && context->services->struct_size >= GOAT_MODULE_IMPORT_SERVICES_SIZE
               ? context->services->imports
               : NULL;
}

GOAT_MODULE_ASSERT(sizeof(goat_module_value_v1) == 16, "module value size");
GOAT_MODULE_ASSERT(offsetof(goat_module_value_v1, payload) == 8, "module payload offset");
GOAT_MODULE_ASSERT(sizeof(goat_module_string_v1) == 16, "module string size");
GOAT_MODULE_ASSERT(offsetof(goat_module_string_v1, length) == 8, "module string length offset");
GOAT_MODULE_ASSERT(offsetof(goat_module_services_v1, allocate) == 8, "module services prefix");
#ifdef __cplusplus
}
#endif
