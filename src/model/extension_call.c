/** @file extension_call.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Mandatory v1 call services through the exact current TLS identity.
 */
#include "extension_call.h"

#include "extension_call_token.h"

/* The public C11 ABI uses an opaque pointer on the qualified Linux/Windows
 * x86/ARM targets. It is only a transport for a uintptr_t identity, never a
 * dereferenceable address. Do not claim this representation on other hosts. */
#if (defined(__linux__) || defined(_WIN32))                                                        \
    && (defined(__i386__) || defined(__x86_64__) || defined(__arm__) || defined(__aarch64__)       \
        || defined(_M_IX86) || defined(_M_X64) || defined(_M_ARM) || defined(_M_ARM64))
#    define EXTENSION_CALL_TOKEN_SUPPORTED 1
#else
#    define EXTENSION_CALL_TOKEN_SUPPORTED 0
#endif

static atomic_uintptr_t sequence;
static _Thread_local extension_call_frame_t *current;

static extension_call_frame_t *active(goat_extension_call_v1 *call) {
    // Never dereference caller-supplied opaque data, even on an invalid input.
    // Only the current thread's exact top frame may serve a request.
    return call && current && call == current->token ? current : NULL;
}

static uint32_t GOAT_MODULE_CALL call_argc(goat_extension_call_v1 *call) {
    extension_call_frame_t *frame = active(call);
    return frame ? frame->argc : 0;
}

static void *GOAT_MODULE_CALL call_state(goat_extension_call_v1 *call) {
    extension_call_frame_t *frame = active(call);
    return frame ? frame->state : NULL;
}

const goat_extension_api_v1 *get_extension_call_api(void) {
    static const goat_extension_api_v1 api = {.struct_size = sizeof(api),
                                              .api_revision = GOAT_EXTENSION_API_REVISION_V1,
                                              .argc = call_argc,
                                              .state = call_state};
    return EXTENSION_CALL_TOKEN_SUPPORTED ? &api : NULL;
}

goat_extension_call_v1 *
begin_extension_call(extension_call_frame_t *frame, size_t argc, void *state) {
    if (!EXTENSION_CALL_TOKEN_SUPPORTED || !frame || frame->token || frame->previous || frame->argc
        || frame->state)
        return NULL;
#if SIZE_MAX > UINT32_MAX
    if (argc > UINT32_MAX)
        return NULL;
#endif
    uintptr_t identity = next_extension_call_token(&sequence);
    if (!identity)
        return NULL;
    goat_extension_call_v1 *token = (goat_extension_call_v1 *)identity;
    // Fail closed if the target cannot transport this opaque identity losslessly.
    if (!token || (uintptr_t)token != identity)
        return NULL;
    *frame = (extension_call_frame_t){current, token, (uint32_t)argc, state};
    current = frame;
    return token;
}

bool end_extension_call(extension_call_frame_t *frame, goat_extension_call_v1 *call) {
    // Compare TLS identity before accessing any caller-supplied frame storage.
    if (!frame || frame != current || !active(call))
        return false;
    current = frame->previous;
    *frame = (extension_call_frame_t){0};
    return true;
}
