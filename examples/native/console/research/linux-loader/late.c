/** @file late.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Same-named dependency opened only after the extension is loaded.
 */
#include <stdint.h>

uint32_t late_marker(void) {
    return MARKER;
}
