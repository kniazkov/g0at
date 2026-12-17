/** @file provider.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Legacy native entry invoking the shared host exit service.
 */
#include "goat/native_abi.h"

#include <stdatomic.h>
#include <stdbool.h>

#ifdef _WIN32
#    include <windows.h>
static SRWLOCK research_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE research_condition = CONDITION_VARIABLE_INIT;
#    define RESEARCH_LOCK() AcquireSRWLockExclusive(&research_lock)
#    define RESEARCH_UNLOCK() ReleaseSRWLockExclusive(&research_lock)
#    define RESEARCH_WAIT()                                                                        \
        SleepConditionVariableSRW(&research_condition, &research_lock, INFINITE, 0)
#else
#    include <pthread.h>
static pthread_mutex_t research_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t research_condition = PTHREAD_COND_INITIALIZER;
#    define RESEARCH_LOCK() pthread_mutex_lock(&research_lock)
#    define RESEARCH_UNLOCK() pthread_mutex_unlock(&research_lock)
#    define RESEARCH_WAIT() pthread_cond_wait(&research_condition, &research_lock)
#endif

static atomic_int research_spin, research_sibling;
static int research_block;

static bool research_probe(int64_t selector) {
    switch (selector) {
        case 259:
            atomic_store(&research_spin, 1);
            while (atomic_load(&research_spin)) {
            }
            break;
        case 260:
            RESEARCH_LOCK();
            research_block = 1;
            for (;;)
                RESEARCH_WAIT();
        case 261:
            while (!atomic_load(&research_spin)) {
            }
            break;
        case 262:
            /* A successful read under this lock means the worker entered its wait. */
            for (;;) {
                RESEARCH_LOCK();
                int ready = research_block;
                RESEARCH_UNLOCK();
                if (ready)
                    break;
            }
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

static uint32_t GOAT_NATIVE_CALL invoke(const goat_native_context_v2_t *context,
                                        uint32_t version,
                                        uint32_t count,
                                        const goat_native_value_v2_t *args,
                                        goat_native_value_v2_t *result) {
    (void)result;
    if (version != GOAT_NATIVE_ABI_VERSION)
        return GOAT_NATIVE_ABI_MISMATCH;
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
