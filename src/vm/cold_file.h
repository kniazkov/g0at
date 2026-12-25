/** @file cold_file.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Deferred source-file entry for a cold child VM.
 */
#pragma once

#include "module_loading.h"

typedef struct cold_file_t cold_file_t;

/** Copy an exact nonempty string name. No filesystem access or compilation. */
cold_file_t *prepare_cold_file(const object_t *entry, bool *invalid);
/** Load and execute the source in this already-created exclusive child VM.
 * Standard streams and arguments must already be installed. Loader diagnostics
 * are routed to this VM's stderr. Source paths are resolved only here. */
int run_cold_file(cold_file_t *file, process_t *child, const module_loading_options_t *options);
/** Release only after the VM's attached graphs/native callback state are gone. */
void destroy_cold_file(cold_file_t *file);
