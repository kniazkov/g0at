/** @file resource_release.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Executor-owned native cleanup scopes; not a public resource type.
 */
#pragma once
#include "lib/resources/resource_control.h"

typedef struct process_t process_t;
typedef struct resource_release_scope_t resource_release_scope_t;

struct resource_release_scope_t {
    process_t *process;                 /**< Borrowed for the duration of this executor frame. */
    resource_release_scope_t *previous; /**< Same OS thread's enclosing frame. */
    resource_cleanup_batch_t batch;     /**< Exclusively owned by this frame. */
    bool admitted;                      /**< This frame has a reviewed completion boundary. */
};

/** Enable resource root publication independently of collection policy, while idle
 * under the execution lock. Enabling promises exclusive host ownership on every run:
 * all external managed references must be registered roots. Does not request GC or
 * enable automatic/forced collections. Default off; partial internal API only. */
bool configure_resource_cleanup(process_t *process, bool enabled, bool exclusive_host);

/** Enter even excluded frames to mask enclosing scopes. Zero-initialized, unique,
 * stack-owned scope; enter/leave on the same OS thread under the model lock. */
void enter_resource_release_scope(resource_release_scope_t *scope,
                                  process_t *process,
                                  bool admitted);
/** Suspend an admitted outer CALL scope for a reviewed native driver whose
 * managed C values already have traced owners. NULL refuses suspension. The VM
 * must separately prove participant/lock/initializer state. Never drains or moves
 * the outer batch, including pending tasks: it remains owned by the suspended CALL
 * and completes only at that executor's return boundary. Resume on the same OS thread before
 * destroying native frames. */
resource_release_scope_t *pause_resource_release_scope(process_t *process);
void resume_resource_release_scope(resource_release_scope_t *scope);

/** Detach only after the full instruction and last-reference cascade have returned.
 * Restores the enclosing scope before any model lock is suspended. */
resource_cleanup_batch_t leave_resource_release_scope(resource_release_scope_t *scope);
/** Borrow the current executor's batch only while holding the model lock. NULL
 * outside an admitted frame, during GC or teardown. Never retain this pointer. */
resource_cleanup_batch_t *model_resource_cleanup_batch(process_t *process);
/** Transfer and clear a native owner during ordinary last-reference destruction.
 * Unsupported boundaries fail closed. No allocation, I/O or model-lock suspension.
 * Production resources must not use this until all their destruction paths are reviewed. */
void release_model_resource(process_t *process, resource_control_t **owner);
