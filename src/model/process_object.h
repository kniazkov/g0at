/** @file process_object.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal ownership and atomic admission of a Process handle.
 */
#pragma once

#include "process.h"
#include "process_control.h"
#include "process_observer_endpoint.h"

typedef struct cold_child_t cold_child_t;

/** These borrowed native views are not Goat properties or foreign managed refs.
 * Valid only while the parent-owned handle is retained under its model lock. */
cold_child_t *created_process_child(object_t *object);
process_completion_t *created_process_completion(object_t *object);
process_control_t *created_process_control(object_t *object);
/** Parent-managed handler edge, NULL when not configured. */
object_t *created_process_callback(object_t *object);

/** Native launch seam for deterministic admission failure/race tests. Launch
 * has the same contract as start_detached_os_thread: a successful call starts
 * a separate thread exactly once and returns without waiting for it. The
 * optional notification runs after commit/gate opening; it must not access
 * either model. No platform callback or context is retained by the worker. */
typedef struct {
    os_thread_status_t (*launch)(os_thread_function_t, void *);
    const process_observer_endpoint_platform_t *endpoint_platform; /**< Native construction seam. */
    process_control_launch_t launch_notifier; /**< Optional idle notification lane fault seam. */
    void (*admitted)(process_completion_t *, void *);
    void *context;
} process_start_platform_t;

/** Under the parent's model lock, admit the actual created handle once.
 * NULL platform uses the normal detached OS executor. False is retryable if
 * no previous launch won. The handle itself remains parent-owned throughout. */
bool start_created_process(object_t *object,
                           thread_t *thread,
                           const process_start_platform_t *platform);
