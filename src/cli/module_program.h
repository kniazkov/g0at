/** @file module_program.h
 * @copyright 2026 Ivan Kniazkov
 * @brief CLI composition of frozen compilation, publication and execution.
 */
#pragma once
#include "lib/process/process_registry.h"
#include "model/extension_host.h"
#include "options.h"
/** Handle descriptors, module archives and source include/import graphs. Plain
 * legacy source/binaries return handled=false without changing the options. */
int try_module_program(const options_t *options,
                       bool *handled,
                       process_registration_t *registration,
                       extension_host_t *extension_host,
                       bool *explicit_exit);
