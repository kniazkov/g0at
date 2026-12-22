/** @file extra.c
 * @copyright 2026 Ivan Kniazkov
 * @brief libc, TLS and late-loading probes for a second library in a namespace.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

uint32_t extra_tls(void) {
    static _Thread_local uint32_t counter;
    return ++counter;
}

uint32_t extra_late(void) {
    void *handle = dlopen("liblate.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle)
        return 0;
    void *symbol = dlsym(handle, "late_marker");
    uint32_t (*marker)(void);
    _Static_assert(sizeof(marker) == sizeof(symbol), "ELF function address");
    memcpy(&marker, &symbol, sizeof(marker));
    uint32_t value = marker ? marker() : 0;
    dlclose(handle);
    return value;
}

uint32_t extra_libc(char *output, size_t size) {
    static const char message[] = "goat";
    if (size < sizeof(message))
        return 0;
    // Force libc resolution and free on the same side of the boundary.
    char *local = strdup(message);
    if (!local)
        return 0;
    memcpy(output, local, sizeof(message));
    free(local);
    return sizeof(message);
}

uint32_t extra_hold(void (*host_wait)(void *), void *context) {
    // B remains on the worker stack while the host closes A. A tail call would not test that.
    host_wait(context);
    return extra_tls();
}
