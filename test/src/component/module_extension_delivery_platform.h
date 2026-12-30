/** @file module_extension_delivery_platform.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact checked-platform delivery registry fixture.
 */
#pragma once
#include "module_extension_image.h"

typedef struct module_graph module_graph_t;

module_graph_t *test_extension_delivery_graph(const void *bytes, size_t size, const char *label);
void test_extension_delivery_graph_free(module_graph_t *graph);

void test_extension_delivery_platform(module_graph_t *first,
                                      module_graph_t *same,
                                      module_graph_t *broken,
                                      module_graph_t *missing,
                                      const char *parent,
                                      const goat_native_environment *host,
                                      const goat_extension_api_v1 *api);
