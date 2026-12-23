/** @file provider.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Legacy native entry invoking the shared host exit service.
 */
#include "goat/native_abi.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>

#ifdef _WIN32
#    include <windows.h>
static atomic_int research_block;
#else
#    include <pthread.h>
static pthread_mutex_t research_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t research_condition = PTHREAD_COND_INITIALIZER;
static int research_block;
#endif

static atomic_int research_spin, research_sibling;

static void park_research_worker(void) {
#ifdef _WIN32
    HANDLE gate = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!gate)
        abort();
    /* The event is private to this activation and never signaled. */
    atomic_store(&research_block, 1);
    (void)WaitForSingleObject(gate, INFINITE);
    CloseHandle(gate);
    abort(); /* Success and failure alike must not masquerade as an exit request. */
#else
    if (pthread_mutex_lock(&research_lock))
        abort();
    research_block = 1;
    for (;;)
        if (pthread_cond_wait(&research_condition, &research_lock))
            abort();
#endif
}

static void await_research_park(void) {
#ifdef _WIN32
    /* The marker proves the real event exists; no sleep-based scheduling assumption. */
    while (!atomic_load(&research_block)) {
        Sleep(0);
    }
#else
    /* Acquiring the lock proves the worker released it in the wait. */
    for (;;) {
        if (pthread_mutex_lock(&research_lock))
            abort();
        const int ready = research_block;
        if (pthread_mutex_unlock(&research_lock))
            abort();
        if (ready)
            return;
    }
#endif
}

static bool research_probe(int64_t selector) {
    switch (selector) {
        case 259:
            atomic_store(&research_spin, 1);
            while (atomic_load(&research_spin)) {
            }
            break;
        case 260:
            park_research_worker();
            break;
        case 261:
            while (!atomic_load(&research_spin)) {
            }
            break;
        case 262:
            await_research_park();
            break;
        case 263:
            atomic_store(&research_sibling, 1);
            while (atomic_load(&research_sibling)) {
            }
            break;
        case 264:
            while (!atomic_load(&research_sibling)) {
            }
            break;
        default:
            return false;
    }
    return true;
}

static uint32_t division_failure_inner(const goat_native_context_v2_t *context) {
    goat_native_report_frame(context, 2);
    if (!goat_native_allocate(context, 127))
        abort();
    return GOAT_NATIVE_DIVISION_BY_ZERO;
}

static uint32_t GOAT_NATIVE_CALL invoke(const goat_native_context_v2_t *context,
                                        uint32_t version,
                                        uint32_t count,
                                        const goat_native_value_v2_t *args,
                                        goat_native_value_v2_t *result) {
    (void)result;
    if (version != GOAT_NATIVE_ABI_VERSION)
        return GOAT_NATIVE_ABI_MISMATCH;
    if (count == 1 && args[0].value.integer == 266)
        return UINT32_MAX;
    if (count == 1 && args[0].value.integer == 267) {
        (void)goat_native_request_exit(context, 1, GOAT_NATIVE_I64, 7);
        return GOAT_NATIVE_DIVISION_BY_ZERO;
    }
    if (count == 1 && args[0].value.integer == 265) {
        uint32_t status = goat_native_println_int(context, -37);
        if (status != GOAT_NATIVE_OK)
            return status;
        return division_failure_inner(context);
    }
    if (count == 1 && args[0].value.integer == 257)
        return GOAT_NATIVE_HOST_EXCEPTION;
    if (count == 1 && args[0].value.integer == 258) {
        (void)goat_native_request_exit(context, 1, GOAT_NATIVE_I64, 256);
        *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 0};
        return GOAT_NATIVE_OK;
    }
    if (count == 1 && args[0].value.integer >= 259 && research_probe(args[0].value.integer)) {
        *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 0};
        return GOAT_NATIVE_OK;
    }
    return goat_native_request_exit(context,
                                    count,
                                    count ? args[0].type : 0,
                                    count ? args[0].value.integer : 0);
}

static const uint32_t arguments[] = {GOAT_NATIVE_I64};
static const goat_native_entry_v2_t entry = {0, 1, 1, GOAT_NATIVE_I64, arguments, invoke, NULL, 0};
static const goat_native_module_v2_t module = {GOAT_NATIVE_ABI_VERSION,
                                               sizeof(goat_native_module_v2_t),
                                               sizeof(goat_native_value_v2_t),
                                               _Alignof(goat_native_value_v2_t),
                                               sizeof(goat_native_entry_v2_t),
                                               sizeof(void *),
                                               1,
                                               &entry};

GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL
goat_native_query_v2(uint32_t version) {
    return version == GOAT_NATIVE_ABI_VERSION ? &module : NULL;
}
