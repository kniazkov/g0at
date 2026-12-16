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
    FREE(block);
}

static void GOAT_NATIVE_CALL deallocate_all_memory(void *state) {
    native_memory_t *memory = state;
    while (memory->first)
        deallocate_memory(state, memory->first + 1);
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

static uint32_t GOAT_NATIVE_CALL begin_effect(void *state) {
    native_memory_t *memory = state;
    if (!memory->call)
        return GOAT_NATIVE_BAD_REQUEST;
    native_begin_effect(memory->call);
    return GOAT_NATIVE_OK;
}

/** @brief Shared immutable table; mutable state belongs exclusively to each invocation. */
static const goat_native_services_v2_t services = {sizeof(goat_native_services_v2_t),
                                                   allocate_memory,
                                                   deallocate_memory,
                                                   deallocate_all_memory,
                                                   string_is_space,
                                                   string_to_upper,
                                                   string_to_lower,
                                                   request_exit,
                                                   report_frame,
                                                   begin_effect};

goat_native_context_v2_t init_native_context(native_memory_t *memory) {
    return (goat_native_context_v2_t){&services, memory};
}
