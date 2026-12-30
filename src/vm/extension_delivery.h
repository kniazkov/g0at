/** @file extension_delivery.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared non-VM extension delivery sidecar.
 */
#pragma once
#include "module/module_extension_image.h"
#include "module_graph.h"

typedef struct goat_extension_delivery goat_extension_delivery;
typedef struct goat_extension_cleanup_owner goat_extension_cleanup_owner;
typedef struct goat_extension_setup_ticket goat_extension_setup_ticket;

/** One checked platform context per exact container/node. Creation only
 * allocates/validates context; actual loading belongs to image.begin_call.
 * A failed destroy retains the context and its obligations. Factory context
 * is borrowed for the whole delivery; no VM-managed state or lock reentry.
 */
typedef struct {
    bool (*create)(void *context,
                   const goat_module_container *container,
                   const goat_extension_api_v1 *api,
                   void **owner,
                   goat_extension_image_receiver *receiver,
                   char **diagnostic);
    bool (*destroy)(void *context, void **owner, char **diagnostic);
    void *context;
} goat_extension_delivery_factory;

/** Explicit checked OS factory. Unsupported platforms fail closed; no raw
 * receiver or ordinary dlopen fallback. Caller supplies actual host table. */
/** Pure capability of the compiled checked loader for these actual host facts.
 * Does not construct a context or inspect any extension file. */
bool goat_extension_delivery_platform_available(const goat_native_environment *host);
goat_extension_delivery_factory goat_extension_delivery_platform_factory(void);

/** Separate shared owner of one exact verified graph. No file access, loader
 * creation, variant selection or managed VM objects. Caller must explicitly
 * pass this same retained sidecar when cloning/attaching a delivery. */
bool goat_extension_delivery_create(const module_graph_t *graph, goat_extension_delivery **out);
bool goat_extension_delivery_retain(goat_extension_delivery *delivery);
const module_graph_t *goat_extension_delivery_graph(const goat_extension_delivery *delivery);

/** Configure once before any instance admission. Copies actual facts, ABI
 * table and trusted existing parent pathname; no filesystem operation.
 * The factory owns no managed values; its context and parent hierarchy
 * remain valid until successful final release. Does not authorize a VM. */
bool goat_extension_delivery_configure(goat_extension_delivery *delivery,
                                       const goat_native_environment *environment,
                                       const goat_extension_abi_support *supported,
                                       size_t support_count,
                                       const char *parent,
                                       const goat_extension_api_v1 *api,
                                       const goat_extension_delivery_factory *factory);

/** Configure once or accept exactly matching immutable host facts, API and
 * factory and already bound cleanup-owner identities. Differences reject without
 * changing the shared owner; explicitly bind a snapshot host before this call.
 * NULL owner is accepted only for an unbound standalone delivery.
 * Unknown version components are not facts. Existing strict configure() keeps
 * its one-shot behavior; this form supports explicitly configured VM aliases. */
bool goat_extension_delivery_ensure_configured(goat_extension_delivery *delivery,
                                               goat_extension_cleanup_owner *owner,
                                               const goat_native_environment *environment,
                                               const goat_extension_abi_support *supported,
                                               size_t support_count,
                                               const char *parent,
                                               const goat_extension_api_v1 *api,
                                               const goat_extension_delivery_factory *factory);

/** Read-only exact node/container/group lookup. Absent owner => COLD, never
 * implicitly allocate, extract, create platform context or wait on an opener.
 * Setup in progress remains COLD; a cached setup failure is FAILED with zero
 * actual opens. Cached failure is an owned copy. Invalid identity returns false. */
bool goat_extension_delivery_query(goat_extension_delivery *delivery,
                                   size_t node,
                                   const goat_module_container *container,
                                   const char *group,
                                   goat_extension_image_statistics *out,
                                   goat_extension_image_error *error);

/** Create a distinct instance for an explicit allowed admission. Shared
 * owner is created once for this exact group, not keyed by name/hash alone.
 * This never opens code; begin_call opens lazily under its own image pin.
 * Caller must retain a delivery reference while any instance or code-use
 * token can survive. Repeat aliases reuse the same instance, not this API.
 * No match/denial or context setup failure isn't an image open failure.
 * This may inspect the trusted parent path; do not hold a VM execution lock.
 */
goat_extension_image_status goat_extension_delivery_instance(goat_extension_delivery *delivery,
                                                             size_t node,
                                                             const goat_module_container *container,
                                                             const char *group,
                                                             bool allowed,
                                                             goat_extension_instance **out,
                                                             goat_extension_image_error *error);

/** Single-use cancellable setup ticket. Caller retains this exact delivery
 * until the setup thread and every cancelling/observing thread have returned
 * and the ticket is destroyed. Exact node/container/canonical group are
 * bound at creation, not supplied again when entering. Caller checks policy
 * before creation. Creation and cancellation have no foreign
 * callbacks, filesystem access, loader operations or extraction. */
bool goat_extension_setup_ticket_create(goat_extension_delivery *delivery,
                                        size_t node,
                                        const goat_module_container *container,
                                        const char *group,
                                        goat_extension_setup_ticket **out);
void goat_extension_setup_ticket_cancel(goat_extension_setup_ticket *ticket);
void goat_extension_setup_ticket_destroy(goat_extension_setup_ticket **ticket);

/** Signal-driven test/diagnostic observation of an actual registered waiter.
 * No polling; absolute monotonic deadline is only a watchdog. Returns false
 * if setup completed, was cancelled before waiting, or timeout elapsed. */
bool goat_extension_setup_ticket_wait_observed(goat_extension_setup_ticket *ticket,
                                               uint64_t deadline_ms);

/** Cancellable setup outside model lock. Exactly one node context and each
 * group's bundle/image are prepared; cached failure is copied per caller.
 * Cancelled waiter promptly returns STOPPED, a cancelled opener safely
 * publishes the shared result but does not receive an instance. Cancellation
 * does not interrupt a foreign factory or deny another VM. No code opens
 * until an admitted instance separately calls begin_call(). */
goat_extension_image_status
goat_extension_delivery_instance_with_ticket(goat_extension_setup_ticket *ticket,
                                             bool allowed,
                                             goat_extension_instance **out,
                                             goat_extension_image_error *error);

/** Release one retained reference. The last release must be serialized;
 * BUSY, unload/cleanup or context failure preserve the reference and exact
 * graph/context/lease ownership. Retry explicitly after owners drain or
 * dependency cleanup progresses; never silently drop or forcibly unload.
 * The error owns copied primary and secondary diagnostics; node/group
 * identification is through the existing image error diagnostic text.
 * Does not invoke init/dispose or enter a platform scope. */
goat_extension_image_status goat_extension_delivery_release(goat_extension_delivery **delivery,
                                                            goat_extension_image_error *error);

/** Explicit host-owned residual cleanup queue, not a global image cache.
 * Allocation only. Host pointer must remain alive until destroy succeeds.
 * A configured snapshot delivery registers exactly once, independent of VM
 * clones; any outstanding delivery, queued cleanup or retry returns BUSY
 * without consuming the host. No automatic cleanup on destruction.
 */
bool goat_extension_cleanup_owner_create(goat_extension_cleanup_owner **out);
goat_extension_image_status
goat_extension_cleanup_owner_destroy(goat_extension_cleanup_owner **owner);

/** Explicit owner obligation for a configured VM even before its first
 * delivery. Destroy remains BUSY until this VM configuration is released.
 * Host lifetime operations are externally serialized; no foreign work. */
bool goat_extension_cleanup_owner_hold_config(goat_extension_cleanup_owner *owner);
void goat_extension_cleanup_owner_release_config(goat_extension_cleanup_owner *owner);

/** Install the exact host cleanup owner before controlled delivery configuration.
 * Idempotent for the same owner; cannot replace or adopt a previously configured
 * standalone delivery. Retains a host obligation until final delivery destruction.
 */
bool goat_extension_delivery_bind_cleanup_owner(goat_extension_delivery *delivery,
                                                goat_extension_cleanup_owner *owner);

/** Snapshot release may consume the last reference and perform checked teardown
 * only if allow_foreign is true. Otherwise only a shared reference or fully
 * cold allocation may be dropped. On failure, transfer the exact retained
 * delivery plus owned first diagnostic into the explicitly bound host queue.
 * Caller holds no model lock for allow_foreign=true. Without a bound host,
 * failure is an internal invariant violation (unconfigured snapshot is cold).
 * Always clears the caller's reference, including when adopted by host.
 */
goat_extension_image_status
goat_extension_delivery_release_snapshot(goat_extension_delivery **delivery, bool allow_foreign);

/** Query queued residual obligations only (in-progress retry is detached).
 * No I/O/loader/cleanup. Identity borrowed until next retry; diagnostics
 * are independently owned copies (initialize both error outputs with {0}).
 * First cause is never overwritten by later cleanup failures.
 */
size_t goat_extension_cleanup_pending(goat_extension_cleanup_owner *owner);
bool goat_extension_cleanup_read(goat_extension_cleanup_owner *owner,
                                 size_t index,
                                 const goat_extension_delivery **identity,
                                 goat_extension_image_error *first,
                                 goat_extension_image_error *latest);

/** Retry one detached batch, outside host mutex and every model lock; new
 * entries join the next batch. Persistent failure retains owner and both
 * diagnostics; no polling or retry loop. Concurrent retry returns BUSY.
 * Return first failure status encountered, or OK if this batch drained.
 */
goat_extension_image_status goat_extension_cleanup_retry(goat_extension_cleanup_owner *owner);
