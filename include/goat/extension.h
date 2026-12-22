/** @file extension.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Public C11 contract for separately built Goat extensions (ABI v1).
 */
#pragma once
#include "module_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Identifies the extension ABI, independently of specialization and archive versions. */
#define GOAT_EXTENSION_ABI_V1 1u
/** Highest service revision declared by this header. */
#define GOAT_EXTENSION_API_REVISION_V1 1u

/** Set this consistently when building an extension for an older service prefix. */
#ifndef GOAT_EXTENSION_MIN_API_REVISION
#    define GOAT_EXTENSION_MIN_API_REVISION GOAT_EXTENSION_API_REVISION_V1
#endif

/** Status values are fixed-width at the ABI boundary, not a C enum type. */
typedef uint32_t goat_extension_status_v1;

enum {
    GOAT_EXT_OK = 0,
    GOAT_EXT_INVALID_ARGUMENT = 1,
    GOAT_EXT_OUT_OF_MEMORY = 2,
    GOAT_EXT_EXTERNAL_ERROR = 3
};

/** Borrowed invocation context; never retained after the entry function returns. */
typedef struct goat_extension_call_v1 goat_extension_call_v1;

/** Host service table. Read an optional member only after checking both its
 * revision and byte extent. Append slots at the end; never move or repurpose one.
 */
typedef struct goat_extension_api_v1 {
    /** Number of readable bytes in this host table. */
    uint32_t struct_size;
    /** Highest service revision provided by the host. */
    uint32_t api_revision;
    /** Argument count of the current call. Available since revision 1. */
    uint32_t(GOAT_MODULE_CALL *argc)(goat_extension_call_v1 *call);
    /** Borrow the instance's state, or NULL if absent. Since revision 1. */
    void *(GOAT_MODULE_CALL *state)(goat_extension_call_v1 *call);
} goat_extension_api_v1;

/** Minimum table prefix required by a revision 1 extension. */
#define GOAT_EXTENSION_API_V1_REV1_SIZE                                                            \
    (offsetof(goat_extension_api_v1, state) + sizeof(((goat_extension_api_v1 *)0)->state))
/** Check an ABI slot's byte extent before accessing the slot itself. */
#define GOAT_EXTENSION_FIELD_AVAILABLE(type, field, size)                                          \
    ((size) >= offsetof(type, field) + sizeof(((type *)0)->field))

/** One extension entry point; return a status, never an internal Goat value. */
typedef goat_extension_status_v1(GOAT_MODULE_CALL *goat_extension_entry_v1)(
    const goat_extension_api_v1 *api,
    goat_extension_call_v1 *call);
/** Initialize a private block, or receive NULL if no block was requested. */
typedef goat_extension_status_v1(GOAT_MODULE_CALL *goat_extension_init_v1)(void *data);
/** Dispose resources owned by a successfully prepared instance. */
typedef void(GOAT_MODULE_CALL *goat_extension_dispose_v1)(void *data);

/** Size and alignment of an optional per-instance block owned by the VM. */
typedef struct goat_extension_state_v1 {
    size_t size;
    size_t alignment;
} goat_extension_state_v1;

/** Stable descriptor prefix plus optional lifecycle data.
 * Use its struct_size before reading later fields. The descriptor and function
 * pointers are borrowed from the loaded image; they cannot outlive that image.
 */
typedef struct goat_extension_descriptor_v1 {
    /** Number of readable bytes in this descriptor. */
    uint32_t struct_size;
    /** Extension ABI identifier; unrelated to the native specialization ABI. */
    uint32_t abi_version;
    /** Lowest service revision required by every mandatory path. */
    uint32_t min_api_revision;
    /** Required bytes of the host service table, including the table prefix. */
    uint32_t min_api_size;
    /** Optional state block. Both fields are zero if state was omitted. */
    goat_extension_state_v1 state;
    /** Optional initializer, called before the instance is published. */
    goat_extension_init_v1 init;
    /** Optional disposer, called only for a successfully prepared instance. */
    goat_extension_dispose_v1 dispose;
} goat_extension_descriptor_v1_t;

/** Describe a complete C object type used as state. */
// clang-format off: clang-format 18.1.3 and 18.1.8 disagree on this initializer.
#define GOAT_STATE(type) {sizeof(type), _Alignof(type)}
// clang-format on

/** Define the immutable descriptor export in exactly one C translation unit.
 * Optional designated fields: .state, .init, .dispose. An empty declaration
 * has no state block and no lifecycle handlers. The macro itself runs no code.
 */
#define GOAT_EXTENSION_V1(...)                                                                     \
    _Static_assert(GOAT_EXTENSION_MIN_API_REVISION == 1u, "unsupported extension API revision");   \
    GOAT_MODULE_EXPORT const goat_extension_descriptor_v1_t goat_extension_descriptor_v1 = {       \
        .struct_size = sizeof(goat_extension_descriptor_v1_t),                                     \
        .abi_version = GOAT_EXTENSION_ABI_V1,                                                      \
        .min_api_revision = GOAT_EXTENSION_MIN_API_REVISION,                                       \
        .min_api_size = GOAT_EXTENSION_API_V1_REV1_SIZE,                                           \
        __VA_ARGS__}

#ifdef __cplusplus
}
#endif
