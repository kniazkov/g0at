/** @file resource_release.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Isolated cleanup ownership across OS threads and nested executor frames.
 */
#include "resource_release.h"

#include "process.h"

#include <stdlib.h>

static _Thread_local resource_release_scope_t *current;

bool configure_resource_cleanup(process_t *process, bool enabled, bool exclusive_host) {
    if (!process || !os_mutex_depth(process->execution_mutex) || process->execution
        || process->gc_session || process->destroying || process->gc_collecting
        || process->draining_releases || process->pending_releases || (enabled && !exclusive_host))
        return false;
    process->resource_cleanup_enabled = enabled;
    return true;
}

void enter_resource_release_scope(resource_release_scope_t *scope,
                                  process_t *process,
                                  bool admitted) {
    if (!scope || scope->process || !os_mutex_depth(process->execution_mutex))
        abort();
    *scope = (resource_release_scope_t){.process = process,
                                        .previous = current,
                                        .admitted = admitted && !current};
    current = scope;
}

resource_release_scope_t *pause_resource_release_scope(process_t *process) {
    if (!model_resource_cleanup_batch(process) || process->draining_releases
        || process->pending_releases)
        return NULL;
    resource_release_scope_t *scope = current;
    current = NULL;
    return scope;
}

void resume_resource_release_scope(resource_release_scope_t *scope) {
    if (!scope)
        return;
    if (current || !scope->admitted || !os_mutex_depth(scope->process->execution_mutex))
        abort();
    current = scope;
}

resource_cleanup_batch_t leave_resource_release_scope(resource_release_scope_t *scope) {
    if (current != scope || !os_mutex_depth(scope->process->execution_mutex)
        || scope->process->draining_releases || scope->process->pending_releases)
        abort();
    resource_cleanup_batch_t batch = take_resource_cleanup_batch(&scope->batch);
    current = scope->previous;
    *scope = (resource_release_scope_t){0};
    return batch;
}

resource_cleanup_batch_t *model_resource_cleanup_batch(process_t *process) {
    if (!current || current->process != process || !current->admitted
        || !os_mutex_depth(process->execution_mutex) || process->gc_collecting
        || process->destroying)
        return NULL;
    return &current->batch;
}

void release_model_resource(process_t *process, resource_control_t **owner) {
    if (!owner || !*owner)
        return;
    resource_cleanup_batch_t *batch = process->destruction_batch;
    if (!batch)
        batch = model_resource_cleanup_batch(process);
    if (!batch)
        abort();
    resource_control_t *control = *owner;
    *owner = NULL;
    release_resource_control(control, batch);
}
