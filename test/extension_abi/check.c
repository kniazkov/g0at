/** @file check.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Cross-platform loader harness for independent extension ABI fixtures.
 */
#include "frozen_extension_v1.h"
#include "goat/extension.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#    include <windows.h>
typedef HMODULE library_handle;
typedef FARPROC library_symbol;
#    define OPEN_LIBRARY(path) LoadLibraryA(path)
#    define FIND_SYMBOL(handle, name) GetProcAddress(handle, name)
#    define CLOSE_LIBRARY(handle) FreeLibrary(handle)
#else
#    include <dlfcn.h>
typedef void *library_handle;
typedef void *library_symbol;
#    define OPEN_LIBRARY(path) dlopen(path, RTLD_NOW | RTLD_LOCAL)
#    define FIND_SYMBOL(handle, name) dlsym(handle, name)
#    define CLOSE_LIBRARY(handle) dlclose(handle)
#endif

#define SAME_OFFSET(current, frozen, field)                                                        \
    _Static_assert(offsetof(current, field) == offsetof(frozen, field), "ABI v1 offset: " #field)

SAME_OFFSET(goat_extension_api_v1, frozen_api, struct_size);
SAME_OFFSET(goat_extension_api_v1, frozen_api, api_revision);
SAME_OFFSET(goat_extension_api_v1, frozen_api, argc);
SAME_OFFSET(goat_extension_api_v1, frozen_api, state);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, struct_size);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, abi_version);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, min_api_revision);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, min_api_size);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, state);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, init);
SAME_OFFSET(goat_extension_descriptor_v1_t, frozen_descriptor, dispose);
_Static_assert(sizeof(goat_extension_status_v1) == 4, "ABI status width");
_Static_assert(_Alignof(goat_extension_api_v1) == _Alignof(frozen_api), "API alignment");
_Static_assert(_Alignof(goat_extension_descriptor_v1_t) == _Alignof(frozen_descriptor),
               "descriptor alignment");

struct goat_extension_call_v1 {
    uint32_t argc;
    uint32_t state;
};

static uint32_t GOAT_MODULE_CALL mock_argc(goat_extension_call_v1 *call) {
    return call->argc;
}

static void *GOAT_MODULE_CALL mock_state(goat_extension_call_v1 *call) {
    return &call->state;
}

static int check_frozen(library_handle handle, const frozen_descriptor *descriptor) {
    // This same image sees the revision 1 prefix, whether or not a tail follows it.
    const frozen_api api1 = {GOAT_EXTENSION_API_V1_REV1_SIZE, 1, mock_argc, mock_state};

    const struct {
        frozen_api prefix;
        void *future_slot;
    } api2 = {{sizeof(api2), 2, mock_argc, mock_state}, NULL};

    frozen_api short_api = api1;
    short_api.struct_size = offsetof(goat_extension_api_v1, state);
    struct goat_extension_call_v1 call = {2, 40};
    frozen_entry run;
    library_symbol symbol = FIND_SYMBOL(handle, "frozen_read");
    _Static_assert(sizeof(run) == sizeof(symbol), "loader function-pointer size");
    memcpy(&run, &symbol, sizeof(run));

    return descriptor->struct_size == sizeof(*descriptor) && descriptor->abi_version == 1u
           && descriptor->min_api_revision == 1u
           && descriptor->min_api_size == GOAT_EXTENSION_API_V1_REV1_SIZE
           && !GOAT_EXTENSION_FIELD_AVAILABLE(goat_extension_api_v1, state, short_api.struct_size)
           && run != NULL && run(&short_api, &call) == 2 && run(&api1, &call) == 42
           && run(&api2.prefix, &call) == 42;
}

static int check_current(const goat_extension_descriptor_v1_t *descriptor, int variant) {
    if (descriptor->struct_size != sizeof(*descriptor)
        || descriptor->abi_version != GOAT_EXTENSION_ABI_V1 || descriptor->min_api_revision != 1u
        || descriptor->min_api_size != GOAT_EXTENSION_API_V1_REV1_SIZE)
        return 0;
    if (variant < 3)
        return descriptor->state.size == 0 && descriptor->state.alignment == 0
               && descriptor->dispose == NULL
               && (variant == 1
                       ? descriptor->init == NULL
                       : descriptor->init != NULL && descriptor->init(NULL) == GOAT_EXT_OK);

    if (descriptor->state.size != 16 || descriptor->state.alignment != 16
        || descriptor->init == NULL || descriptor->dispose == NULL)
        return 0;

    // Align allocated storage without depending on an OS-specific aligned allocator.
    void *allocation = malloc(16 + 15);
    if (!allocation)
        return 0;
    uintptr_t address = (uintptr_t)allocation;
    void *storage = (void *)((address + 15u) & ~(uintptr_t)15u);
    int ok = descriptor->init(storage) == GOAT_EXT_OK;
    if (ok) {
        uint32_t counter;
        memcpy(&counter, storage, sizeof(counter));
        ok = counter == 41;
        descriptor->dispose(storage);
        memcpy(&counter, storage, sizeof(counter));
        ok = ok && counter == 42;
    }
    free(allocation);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 5)
        return 2;
    for (int i = 1; i < argc; ++i) {
        library_handle handle = OPEN_LIBRARY(argv[i]);
        if (!handle) {
            fprintf(stderr, "cannot load ABI fixture: %s\n", argv[i]);
            return 1;
        }
        library_symbol symbol = FIND_SYMBOL(handle, "goat_extension_descriptor_v1");
        const void *descriptor;
        _Static_assert(sizeof(descriptor) == sizeof(symbol), "loader data-pointer size");
        memcpy(&descriptor, &symbol, sizeof(descriptor));
        int ok = descriptor
                 && (i == 4 ? check_frozen(handle, descriptor) : check_current(descriptor, i));
        CLOSE_LIBRARY(handle);
        if (!ok) {
            fprintf(stderr, "extension ABI fixture %d failed: %s\n", i, argv[i]);
            return 1;
        }
    }
    puts("extension ABI v1: four independent images, stable revision 1 prefix");
    return 0;
}
