/** @file tls.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Forces a nontrivial initial-exec TLS segment for the loader limit probe.
 */
#include <stddef.h>
#include <stdint.h>

uint32_t tls_byte(size_t index) {
    static _Thread_local unsigned char storage[1024];
    return ++storage[index % sizeof(storage)];
}
