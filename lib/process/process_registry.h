/** @file process_registry.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native registry of admitted Goat VM lifetimes for one interpreter invocation.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct process_registry_t process_registry_t;

/** A single identity owned by an executor or its launch coordinator. Zero-initialize
 * before use. Do not copy, move, or release its memory while operations can use it.
 */
typedef struct process_registration_t {
    process_registry_t *registry;
    struct process_registration_t *next;

    enum {
        PROCESS_REGISTRATION_EMPTY,
        PROCESS_REGISTRATION_RESERVED,
        PROCESS_REGISTRATION_RUNNING,
        PROCESS_REGISTRATION_QUARANTINED,
        PROCESS_REGISTRATION_RETIRED
    } state;

    bool initial;
    bool attached; /**< At most one executor VM may borrow this identity. */
    uint8_t quarantined_code;
} process_registration_t;

/** Register the initial VM (or the CLI which hosts its lifetime). */
process_registry_t *create_process_registry(process_registration_t *initial);

/** Both executor writes use the registry lock. A parent which has already retired
 * cannot admit children. Reserve before creating the OS executor. Commit before
 * unblocking it, or roll back if creation failed. A successful child has its own
 * membership, not a reference to the parent VM. Use a fresh registration per start.
 */
bool reserve_process_registration(process_registration_t *parent, process_registration_t *child);
bool commit_process_registration(process_registration_t *child);
bool rollback_process_registration(process_registration_t *child);

/** Attach the committed registration to exactly one VM. Reject reserved,
 * retired, and already attached members. */
bool attach_process_registration(process_registration_t *member);

/** Change host readiness without publishing completion. A quarantined member
 * continues owning its activation and registration until actual teardown. */
bool set_process_registration_quarantine(process_registration_t *member,
                                         bool quarantined,
                                         uint8_t code);

/** Retire a running or quarantined member after actual teardown. */
bool retire_process_registration(process_registration_t *member, uint8_t code);

/** As retirement, but consumes a heap-allocated noninitial member (CALLOC).
 * Release its memory under the registry lock before observers see quiescence.
 * Failure leaves ownership unchanged. */
bool retire_owned_process_registration(process_registration_t *member,
                                       uint8_t code,
                                       bool detached_exit_cleanup);

/** Read after host quiescence. True only if an executor retired with an
 * intentionally detached, dispatched exit-flush lane still owning resources. */
bool process_registry_has_detached_cleanup(process_registry_t *registry);

/** Observes the same quiescence predicate as wait, without blocking. */
bool read_process_registry_code(process_registry_t *registry, uint8_t *code);

/** Wait for the initial code and an empty registry, including outstanding reservations.
 * The CLI supervisor waits here; a registered executor must not wait for itself.
 */
uint8_t wait_process_registry(process_registry_t *registry);

/** Nonblocking observation for the host only; never publishes VM completion. */
bool process_registry_host_ready(process_registry_t *registry);

/** Sole host supervisor, never a registered executor. Wait for normal teardown
 * or atomically seal the last-host boundary when only stopped, pinned VMs
 * remain. The latter uses the existing non-unwinding OS exit. */
uint8_t finish_process_registry_host(process_registry_t *registry);

/** The supervisor destroys only after the registry is quiescent and has no other users. */
void destroy_process_registry(process_registry_t *registry);
