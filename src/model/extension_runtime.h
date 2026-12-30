/** @file extension_runtime.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent extension policy, metadata-only availability and test receiver.
 */
#pragma once
#include "extension_function.h"
#include "extension_host.h"
#include "module/module_extension.h"

/** Synchronous trusted test receiver; values and binding are borrowed only
 * for the call. It runs under the VM lock, cannot release it or retain managed
 * references, and returns an owned result/borrowed exception trace like a
 * builtin. This is not the SDK call frame or the OS loader.
 */
typedef operation_result_t (*extension_test_receiver_t)(const extension_function_binding_t *binding,
                                                        const goat_extension_selection *selection,
                                                        object_t *const *arguments,
                                                        uint16_t count,
                                                        thread_t *thread,
                                                        void *context);

typedef enum {
    EXTENSION_AVAILABLE,
    EXTENSION_DENIED,
    EXTENSION_NO_PLATFORM,
    EXTENSION_API_MISMATCH,
    EXTENSION_AMBIGUOUS,
    EXTENSION_NO_RECEIVER,
    EXTENSION_INVALID_BINDING
} extension_availability_status_t;

typedef struct {
    extension_availability_status_t status;
    goat_extension_selection selection;
    uint32_t required_revision;
    uint32_t available_revision;
    unsigned platform_reasons;
} extension_availability_t;

/** Configure once, under exclusive pre-execution access. Copy the immutable
 * environment and explicitly supported ABI table. Test context is borrowed
 * until VM teardown; no handler/table is inferred from an SDK header.
 */
bool configure_process_extension_runtime(process_t *process,
                                         const goat_native_environment *environment,
                                         const goat_extension_abi_support *supported,
                                         size_t support_count,
                                         extension_test_receiver_t receiver,
                                         void *context);

/** Attach the actual CLI-owned host and immutable capability before execution.
 * A NULL host retains the previous metadata-only behavior for direct users.
 * Real internal admission is installed only for qualified hosts. No public
 * receiver is installed, and no extraction root is prepared. */
bool prepare_process_extension_host(process_t *process, extension_host_t *host);

/** Inherit the independent production capability/owner only, never another
 * VM's controlled test receiver or slots. Real config is separately owned. Both VMs are exclusively
 * accessible or the parent is protected by its execution lock. */
bool inherit_process_extension_runtime(process_t *child, const process_t *parent);

/** Borrow the real shared host while this VM owns its runtime attachment. */
extension_host_t *get_process_extension_host(const process_t *process);

/** Pure internal readiness candidate, using actual host capability and known
 * producer requirements. Unlike public callable, it does not imply a checked
 * gate is already installed. Controlled test receivers cannot make it true. */
extension_availability_t
query_extension_host_availability(process_t *process, const extension_function_binding_t *binding);

/** Reviewed internal first allowed root request. Rechecks actual binding,
 * policy, host and variant, publishes the CALL roots and suspends the model
 * lock while creating/waiting on the root. No group setup, loading or entry.
 * The caller must retain the VM and its managed roots until return. */
goat_extension_image_status
prepare_process_extension_host_root(thread_t *thread,
                                    const extension_function_binding_t *binding,
                                    const char **root,
                                    goat_extension_image_error *error);

/** Internal separate admission-owner storage. No controlled receiver or slot
 * is inherited or installed by ordinary metadata preparation. */
struct process_extension_admission_t *get_process_extension_admission(const process_t *process);
bool install_process_extension_admission(process_t *process,
                                         const goat_native_environment *environment,
                                         struct process_extension_admission_t *admission);
void clear_process_extension_admission(process_t *process);

/** Free owned config after all managed values have been released. */
void release_process_extension_runtime(process_t *process);

/** Read-only exact binding availability; never calls a receiver, loads a
 * library or caches a policy failure. Caller holds the VM lock/exclusive access.
 */
extension_availability_t query_extension_availability(process_t *process,
                                                      const extension_function_binding_t *binding);

/** Recheck availability, returning a catchable diagnostic or invoking the
 * installed test receiver exactly once. Arguments and receiver owner must
 * be rooted by the caller, which holds the VM lock. No OS loader is used.
 */
operation_result_t dispatch_extension_test_call(const extension_function_binding_t *binding,
                                                object_t *const *arguments,
                                                uint16_t count,
                                                thread_t *thread);
