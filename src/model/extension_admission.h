/** @file extension_admission.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Explicit controlled per-VM group admission, no native invocation.
 */
#pragma once
#include "extension_function.h"
#include "extension_runtime.h"
#include "vm/extension_delivery.h"

/** Install an explicit controlled admission host before execution. This is
 * separate from metadata-only test receiver and never inherited by clones.
 * The owner and factory context outlive every configured delivery; immutable
 * facts/table/path are copied. Does not make public native() callable. */
bool configure_process_extension_admission(process_t *process,
                                           goat_extension_cleanup_owner *owner,
                                           const goat_native_environment *environment,
                                           const goat_extension_abi_support *supported,
                                           size_t support_count,
                                           const char *parent,
                                           const goat_extension_api_v1 *api,
                                           const goat_extension_delivery_factory *factory);

/** Attach the real immutable host configuration once, with no root or group
 * creation. Only called by prepare_process_extension_host; never accepts
 * injected facts, tables, factories or receiver callbacks. */
bool configure_real_extension_admission(process_t *process, extension_host_t *host);

/** Pure actual-host readiness, not yet public callable. The two phases are
 * distinct: a root failure is host-wide, while a checked-image failure is
 * group-local. Caller holds the VM lock or exclusive access. Error output
 * owns copies; no filesystem/loader calls. */
typedef struct {
    extension_availability_t availability;
    extension_host_statistics_t host;
    goat_extension_image_statistics image;
} process_extension_readiness;

goat_extension_image_status
query_process_extension_readiness(process_t *process,
                                  const extension_function_binding_t *binding,
                                  process_extension_readiness *out,
                                  goat_extension_image_error *error);

/** Only explicitly reviewed extension CALL paths may publish GC roots. */
bool process_has_extension_admission(const process_t *process);

/** Internal controlled or actual host-backed call admission: exact declaring binding, one VM-local
 * instance per group, cancellable setup and first checked code pin. Caller
 * holds execution lock and owns managed roots. No entry/activation/init.
 * On success caller must consume pin before return; on stop a late pin is
 * discarded locally. Never invokes a service or native callback. */
goat_extension_image_status admit_process_extension(thread_t *thread,
                                                    const extension_function_binding_t *binding,
                                                    goat_extension_code_use **out,
                                                    goat_extension_image_error *error);

/** Consume the controlled pin while holding the VM lock; the result is never
 * publishable after the process has stopped. No actual native call here. */
goat_extension_image_status
end_process_extension_admission(thread_t *thread, goat_extension_code_use **pin, bool *accepted);

/** Stop all published slots under model lock, including dormant instances;
 * only short metadata/image mutexes are used, no foreign wait or cleanup. */
void stop_process_extension_admissions(process_t *process);

/** Destroy VM-local slots before module_files and delivery snapshots. The
 * active VM and all controlled pins must already be drained. No foreign call. */
void release_process_extension_admission(process_t *process);

/** Read-only internal observation under the VM execution lock. A pending
 * waiter count is published before its scoped wait hook releases that lock. */
typedef struct {
    size_t waiters;
    bool preparing, ready, stopped;
    const goat_extension_instance *instance;
} process_extension_admission_statistics;

bool read_process_extension_admission(process_t *process,
                                      const extension_function_binding_t *binding,
                                      process_extension_admission_statistics *out);
