/** @file extension_host.h
 * @copyright 2026 Ivan Kniazkov
 * @brief CLI-owned native extension host capability and lazy extraction root.
 */
#pragma once
#include "vm/extension_delivery.h"

typedef struct extension_host_t extension_host_t;
typedef struct extension_host_ticket_t extension_host_ticket_t;

typedef enum {
    EXT_HOST_COLD,
    EXT_HOST_CREATING,
    EXT_HOST_READY,
    EXT_HOST_FAILED
} extension_host_phase_t;

typedef struct {
    extension_host_phase_t phase;
    size_t users, tickets, waiters, attempts;
} extension_host_statistics_t;

/** Create only immutable actual host facts and an explicit residual owner;
 * never create a directory or loader context. Unsupported hosts have no API. */
bool create_extension_host(extension_host_t **out);
const goat_native_environment *extension_host_environment(const extension_host_t *host);
const goat_extension_api_v1 *extension_host_api(const extension_host_t *host);
goat_extension_cleanup_owner *extension_host_cleanup_owner(const extension_host_t *host);

/** One retained VM attachment. The CLI supervisor owns the host until all
 * registered executors actually retire (or the OS terminal pinned boundary). */
bool retain_extension_host_vm(extension_host_t *host);
void release_extension_host_vm(extension_host_t *host);

/** Pure observation of root preparation, without a path or loader operation. */
bool read_extension_host(extension_host_t *host, extension_host_statistics_t *out);
/** Pure host-root snapshot including an independently owned cached setup
 * cause. Root failure is host-wide, not a failed delivery group's image. */
bool query_extension_host_root(extension_host_t *host,
                               extension_host_statistics_t *out,
                               goat_extension_image_error *error);

/** Test observation only: called once outside locks before actual directory
 * creation. Install before VM attachments/tickets. Never replaces filesystem
 * creation, API or receiver; caller keeps context alive through teardown. */
bool observe_extension_host_creation(extension_host_t *host,
                                     void (*started)(void *),
                                     void *context);

/** Single-use root preparation ticket. Owner holds it through cancellation
 * and work completion; no I/O on creation/cancellation. */
bool create_extension_host_ticket(extension_host_t *host, extension_host_ticket_t **out);
void cancel_extension_host_ticket(extension_host_ticket_t *ticket);
void destroy_extension_host_ticket(extension_host_ticket_t **ticket);
/** Observe an actual wait episode (deadline is a watchdog only). */
bool wait_extension_host_ticket_observed(extension_host_ticket_t *ticket, uint64_t deadline);
/** Test/diagnostic observation of registered root waiters. No polling or I/O. */
bool wait_extension_host_waiters(extension_host_t *host, size_t count, uint64_t deadline);

/** Request the shared private root on an allowed and reviewed path, outside
 * any VM/model lock. A stopped waiter returns promptly; a stopped creator may
 * publish the root for other VMs but never returns its path to the stopped
 * caller. Success borrows the stable trusted root from the host. No group
 * setup, payload extraction, code load or activation. Error output owns copies. */
goat_extension_image_status prepare_extension_host_root(extension_host_ticket_t *ticket,
                                                        bool allowed,
                                                        const char **path,
                                                        goat_extension_image_error *error);

/** After all VMs/tickets and deliveries are drained, retry one residual batch
 * and remove only this host's exact owned directory. On failure preserve the
 * retained host, original path/identity and cleanup obligation; never delete
 * a replaced or still-used root. Caller owns the error. No implicit retry loop. */
goat_extension_image_status destroy_extension_host(extension_host_t **host,
                                                   goat_extension_image_error *error);
