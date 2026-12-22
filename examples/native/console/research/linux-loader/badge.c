/** @file badge.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Same-SONAME direct dependency linking the same-SONAME ink library.
 */
#include <stdint.h>

extern uint32_t ink_next(void);

uint32_t badge_next(void) {
    return 100u * MARKER + ink_next();
}
