/** @file native_services.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native host services: tracked ALLOC/FREE and interpreter-local character mappings.
 */
#include "native_services.h"

#include "goat/unicode.h"
#include "lib/files/file_system.h"
#include "lib/memory/alignment.h"
#include "lib/memory/allocate.h"

#include <stdio.h>
#include <stdlib.h>

static _Thread_local const native_memory_audit_t *test_audit;

const native_memory_audit_t *set_native_memory_test_audit(const native_memory_audit_t *audit) {
    const native_memory_audit_t *previous = test_audit;
    test_audit = audit;
    return previous;
}

void observe_native_memory(bool module,
                           native_memory_event_t event,
                           const void *context,
                           const void *pointer,
                           size_t size) {
    const native_memory_audit_t *scope = test_audit;
    if (scope && scope->observe)
        scope->observe(scope->state, module, event, context, pointer, size);
}

/** @brief Aligned list header included in the interpreter's tracked allocation. */
struct native_memory_block_t {
    _Alignas(memory_alignment_t) native_memory_block_t *previous;
    native_memory_block_t *next;
};

static void *GOAT_NATIVE_CALL allocate_memory(void *state, size_t size) {
    native_memory_t *memory = state;
    if (!size)
        size = 1;
    if (size > SIZE_MAX - sizeof(native_memory_block_t)) {
        FPUTS("\nAllocation size overflow.\n", stderr);
        exit(EXIT_FAILURE);
    }
    native_memory_block_t *block = ALLOC(sizeof(*block) + size);
    block->previous = NULL;
    block->next = memory->first;
    if (memory->first)
        memory->first->previous = block;
    memory->first = block;
    observe_native_memory(false, NATIVE_MEMORY_ALLOCATE, memory, block + 1, size);
    return block + 1;
}

static void GOAT_NATIVE_CALL deallocate_memory(void *state, void *pointer) {
    if (!pointer)
        return;
    native_memory_t *memory = state;
    native_memory_block_t *block = (native_memory_block_t *)pointer - 1;
    if (block->previous)
        block->previous->next = block->next;
    else
        memory->first = block->next;
    if (block->next)
        block->next->previous = block->previous;
    observe_native_memory(false, NATIVE_MEMORY_FREE, memory, pointer, 0);
    FREE(block);
}

static void GOAT_NATIVE_CALL deallocate_all_memory(void *state) {
    native_memory_t *memory = state;
    observe_native_memory(false, NATIVE_MEMORY_BULK_BEGIN, memory, NULL, 0);
    while (memory->first)
        deallocate_memory(state, memory->first + 1);
    observe_native_memory(false, NATIVE_MEMORY_BULK_END, memory, NULL, 0);
}

/** @brief Uses the same pinned Unicode classification as the interpreter. */
static int GOAT_NATIVE_CALL string_is_space(gchar_t value) {
    return ISSPACE(value);
}

/** @brief Uses the pinned Unicode 17.0.0 simple mapping. */
static gchar_t GOAT_NATIVE_CALL string_to_upper(gchar_t value) {
    return (gchar_t)TOUPPER(value);
}

/** @brief Uses the pinned Unicode 17.0.0 simple mapping. */
static gchar_t GOAT_NATIVE_CALL string_to_lower(gchar_t value) {
    return (gchar_t)TOLOWER(value);
}

static uint32_t GOAT_NATIVE_CALL request_exit(void *state,
                                              uint32_t count,
                                              uint32_t type,
                                              int64_t code) {
    native_memory_t *memory = state;
    return memory->exit_callback ? memory->exit_callback(state, count, type, code)
                                 : GOAT_NATIVE_BAD_REQUEST;
}

static void GOAT_NATIVE_CALL report_frame(void *state, uint32_t id) {
    native_memory_t *memory = state;
    if (memory->call)
        record_native_frame(&memory->call->frames, id);
}

static uint32_t GOAT_NATIVE_CALL println_int(void *state, int64_t value) {
    native_invocation_t *call = ((native_memory_t *)state)->call;
    if (call && native_stop_observed(call))
        return GOAT_NATIVE_STOPPED;
    if (!call || !call->output.println_int)
        return GOAT_NATIVE_BAD_REQUEST;
    return native_println_int(call, value) ? GOAT_NATIVE_OK : GOAT_NATIVE_HOST_EXCEPTION;
}

static uint32_t GOAT_NATIVE_CALL begin_effect(void *state) {
    native_memory_t *memory = state;
    if (memory->call && native_stop_observed(memory->call))
        return GOAT_NATIVE_STOPPED;
    if (!memory->call)
        return GOAT_NATIVE_BAD_REQUEST;
    native_begin_effect(memory->call);
    return GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL poll_stop(void *state) {
    native_invocation_t *call = ((native_memory_t *)state)->call;
    return call && native_stop_observed(call) ? GOAT_NATIVE_STOPPED : GOAT_NATIVE_OK;
}

/** @brief Shared immutable table; mutable state belongs exclusively to each invocation. */
static const goat_native_services_v2_t services = {
    sizeof(goat_native_services_v2_t),

#define GOAT_SERVICE(field, required, result, args, host, bridge, builtin, effect, raises) host,
#include "goat/native_services.def"
#undef GOAT_SERVICE
    poll_stop,
};

goat_native_context_v2_t init_native_context(native_memory_t *memory) {
    return (goat_native_context_v2_t){&services, memory};
}
