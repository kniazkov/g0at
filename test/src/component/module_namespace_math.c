/** @file module_namespace_math.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Test-only real libm dependency in a qualified system-bearing extension.
 */
#include <math.h>

double journal_system_math(double value) {
    return sin(value);
}
