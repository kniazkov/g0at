/** @file module_extension_image.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared delivery-owned extension image and independent VM instance pins.
 */
#pragma once
#include "module_extension_bundle.h"
#include "module_extension_contract.h"

typedef struct goat_extension_image goat_extension_image;
typedef struct goat_extension_instance goat_extension_instance;
typedef struct goat_extension_code_use goat_extension_code_use;

typedef enum {
    GOAT_IMAGE_OK,
    GOAT_IMAGE_ARGUMENT,
    GOAT_IMAGE_DENIED,
    GOAT_IMAGE_STOPPED,
    GOAT_IMAGE_BUNDLE_FAILED,
    GOAT_IMAGE_OPEN_FAILED,
    GOAT_IMAGE_UNLOAD_FAILED,
    GOAT_IMAGE_CLEANUP_FAILED,
    GOAT_IMAGE_SYNC,
    GOAT_IMAGE_BUSY,
    GOAT_IMAGE_UNAVAILABLE
} goat_extension_image_status;

typedef enum {
    GOAT_IMAGE_COLD,
    GOAT_IMAGE_OPENING,
    GOAT_IMAGE_READY,
    GOAT_IMAGE_FAILED,
    GOAT_IMAGE_CLOSING
} goat_extension_image_phase;

/** A loader receiver may reject an image after acquiring a handle. In that
 * case ready=false but handle still transfers to the owner for checked unload.
 * diagnostic is optional owned text (FREE). Ready requires a non-NULL handle.
 */
typedef struct {
    void *handle;
    bool ready;
    char *diagnostic;
} goat_extension_open_result;

/** Internal loader boundary; the live lease is borrowed until close consumes any handle.
 * Open/close execute outside the image mutex and must not reenter this owner.
 * A successful close consumes the handle. A failed close MUST retain it and
 * permit explicit retry; never report failure after consuming the handle.
 * No automatic retry on first open failure. Optional wait observation is
 * invoked under the image lock, synchronously, no reentry or managed state.
 * It observes waiting for image opening or instance initialization.
 * Context remains owned by the caller until successful destruction.
 */
typedef struct {
    goat_extension_open_result (*open)(void *context, const goat_extension_lease *lease);
    bool (*close)(void *context, void *handle, char **diagnostic);
    void (*waiting)(void *context);
    void *context;
    /** Optional checked contract for a live pin in its required platform scope.
     * It must be a read-only nonblocking getter, no reentry or image locking.
     * Raw platform research and fake receivers may leave NULL. */
    const goat_extension_checked_contract *(*contract)(const void *handle);
} goat_extension_image_receiver;

/** Initialize with {0}; clear before reuse. Cached failures copy diagnostics
 * for every caller; all text and bundle error paths are owned by this result.
 * An original open/extraction error and a subsequent unload/cleanup error remain
 * distinct. A failed unload does not authorize removal of its files. */
typedef struct {
    goat_extension_image_status status;
    char *open_diagnostic, *unload_diagnostic;
    goat_extension_bundle_error bundle;
} goat_extension_image_error;

void goat_extension_image_clear_error(goat_extension_image_error *error);
/** Deep-copy independently owned diagnostic text and filesystem paths. */
void goat_extension_image_copy_error(goat_extension_image_error *out,
                                     const goat_extension_image_error *source);
const char *goat_extension_image_status_string(goat_extension_image_status status);

/** Read-only instrumentation; no loader operation. Counts include in-progress
 * code-use pins (opening/waiting) and instance handles retained by those pins. */
typedef struct {
    goat_extension_image_phase phase;
    size_t open_attempts, instances, active_pins, waiters;
} goat_extension_image_statistics;

bool goat_extension_image_read_statistics(goat_extension_image *image,
                                          goat_extension_image_statistics *out);

/** Pure readiness snapshot with a separately owned copy of the original
 * cached open failure. Never acquires a bundle, waits for OPENING or runs
 * receiver code. Initialize error with {0}; clear/reuse as usual. */
bool goat_extension_image_query(goat_extension_image *image,
                                goat_extension_image_statistics *out,
                                goat_extension_image_error *error);

/** Create one owner for one explicit delivery/group, consuming *bundle only on
 * success. The caller separately owns/retains the verified immutable graph or
 * container until final destruction; the image is NOT stored in immutable
 * metadata nor globally deduplicated by name/hash. Independent deliveries have
 * independent owners. No I/O or loader operation here. */
goat_extension_image_status
goat_extension_image_create(goat_extension_bundle **bundle,
                            const goat_extension_image_receiver *receiver,
                            goat_extension_image **out);

/** Create a new VM-local instance handle. Repeat import of the same module
 * instance uses retain on this handle, not another creation. This layer never
 * stores VM/GC pointers or allocates state until explicit preparation.
 * Creation/retain do not load. A failed image is still importable. */
goat_extension_image_status goat_extension_instance_create(goat_extension_image *image,
                                                           goat_extension_instance **out);
goat_extension_image_status goat_extension_instance_retain(goat_extension_instance *instance);

/** Mark the instance stopped without waiting for external code. Wake blocked
 * first-entry waiters, reject future ordinary code uses. Existing pins remain
 * valid for unwinding; a late result must not resume a stopped VM. */
goat_extension_image_status goat_extension_instance_stop(goat_extension_instance *instance);

/** Consume one retained instance reference. Caller retains an instance until
 * its state has been finalized (or a disposal pin owns that obligation);
 * the final release otherwise returns BUSY and preserves the pointer. Outstanding code pins
 * retain the instance and owner even after the last explicit reference releases.
 * A pointer variable must not be concurrently released/used without another ref. */
goat_extension_image_status goat_extension_instance_release(goat_extension_instance **instance);

/** First allowed call starts one shared open attempt. No I/O on denial. Opening
 * and loading are outside the mutex, concurrent callers wait on a condition;
 * stopping a waiter returns promptly without cancelling another VM's attempt.
 * A stopped opener completes its foreign activation safely and receives STOPPED
 * rather than a use token. A successful shared result can be used by other VMs.
 * Owning caller must follow #1019: pin the VM/foreign activation and suspend its
 * execution lock around potentially blocking foreign work. This API does not
 * implement VM entry, state initialization, policy, or actual OS loading.
 */
goat_extension_image_status goat_extension_instance_begin_call(goat_extension_instance *instance,
                                                               bool allowed,
                                                               goat_extension_code_use **out,
                                                               goat_extension_image_error *error);

/** Acquire a one-shot pin for a future destructor of successfully prepared
 * caller-owned state. Only a stopped instance with zero other active/pending
 * pins and a ready image may obtain it. Does not load or execute a destructor;
 * The state disposal operation below decides whether a callback is required.
 * The caller may release its last instance reference while this token is live.
 */
goat_extension_image_status goat_extension_instance_begin_dispose(goat_extension_instance *instance,
                                                                  goat_extension_code_use **out);

/** Borrow the image only during this use. Never retain it past token release. */
void *goat_extension_code_use_handle(const goat_extension_code_use *use);
/** Internal platform activation ownership. The caller owns the code-use token
 * and operations are serialized on its calling thread. A token with an active
 * platform scope cannot be ended until that scope is unwound. */
bool goat_extension_code_use_begin_platform_scope(goat_extension_code_use *use);
bool goat_extension_code_use_end_platform_scope(goat_extension_code_use *use);
/** Consume a use pin. accept_result is true only for an ordinary call whose
 * instance has not stopped at this boundary. An actual VM also checks #1019's
 * process stop state under its execution lock before publishing a result.
 * Dispose pins never produce user results. No unload is invoked here. */
goat_extension_image_status goat_extension_code_use_end(goat_extension_code_use **use,
                                                        bool *accept_result);

/** Explicit final delivery-owner teardown, only when no instances/pins remain.
 * BUSY preserves the owner. Final teardown must be serialized by the owner
 * (no concurrent new instances/destruction). Unload first, then release the
 * retained bundle lease, then destroy bundle. A failed unload retains handle
 * and lease; a failed cleanup retains owner for explicit checked retry. No code
 * unload under active calls/destructors. Does not wait for foreign activations.
 */
goat_extension_image_status goat_extension_image_destroy(goat_extension_image **image,
                                                         goat_extension_image_error *error);

/** Explicitly transfer a failed bundle cleanup obligation after successful
 * unload/no mapped handle or lease and no active instances. No filesystem
 * deletion occurs. Residual pathname is owned (FREE), diagnostic evidence only;
 * never authorizes removal of a replacement. Does not abandon a loaded image. */
goat_extension_image_status
goat_extension_image_abandon_failed_cleanup(goat_extension_image **image, char **residual);

typedef enum {
    GOAT_INSTANCE_STATE_COLD,
    GOAT_INSTANCE_STATE_PREPARING,
    GOAT_INSTANCE_STATE_READY,
    GOAT_INSTANCE_STATE_FAILED,
    GOAT_INSTANCE_STATE_DISPOSING,
    GOAT_INSTANCE_STATE_DISPOSED
} goat_extension_state_phase;

typedef enum {
    GOAT_STATE_OK,
    GOAT_STATE_ARGUMENT,
    GOAT_STATE_NOT_CHECKED,
    GOAT_STATE_STOPPED,
    GOAT_STATE_INIT_FAILED,
    GOAT_STATE_SYNC,
    GOAT_STATE_BUSY
} goat_extension_state_status;

typedef struct {
    goat_extension_state_phase phase;
    uint32_t failure_status; /**< Original native init status or host size failure. */
} goat_extension_state_statistics;

/** Read only, never open or initialize; failure is cached per instance. */
bool goat_extension_instance_state_statistics(goat_extension_instance *instance,
                                              goat_extension_state_statistics *out);

/** Prepare once for an ordinary live pin after successful checked image open
 * and entry into its required platform scope. Call only outside the VM
 * execution lock. Allocation/foreign init run outside the image mutex. If the
 * instance stops, waiters wake; a late successful init is retained solely for
 * later disposal and the caller receives STOPPED. A failed native init
 * returns its original status for every call, without retry or dispose.
 * No actual Goat entry invocation or call-frame API. */
goat_extension_state_status goat_extension_state_prepare(goat_extension_code_use *use,
                                                         uint32_t *failure_status);
/** Borrow prepared state only from an ordinary prepared pin in its required
 * scope. A valid zero-size state returns true and NULL. Pin owns its lifetime. */
bool goat_extension_state_borrow(const goat_extension_code_use *use, void **out);
/** Dispose a successfully prepared state once under the stopped instance's
 * one-shot disposal pin and required scope. No foreign code under mutex.
 * Cold/failed state has no destructor obligation. A READY disposal pin
 * cannot end until this operation has successfully completed. */
goat_extension_state_status goat_extension_state_dispose(goat_extension_code_use *use);
