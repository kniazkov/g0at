/**
 * @file gc.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Garbage Collection for the Goat Virtual Machine.
 */

#include "gc.h"

#include "gc_policy.h"
#include "gc_protocol.h"
#include "gc_stats.h"
#include "lib/memory/allocate.h"
#include "model/context.h"
#include "model/module_files.h"
#include "model/object.h"
#include "model/thread.h"
#include "standalone_images.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

struct gc_root_slot_t {
    object_t *object;
    uint64_t serial;
    size_t next_free;
};

/** @brief Process-local tracing cursor; links are borrowed while the heap is stable. */
typedef struct {
    process_t *process;
    object_t *pending;
    gc_pass_sample_t *sample;
} mark_worklist_t;

/** @brief Marks once and enqueues non-leaves; even weak edges are visible to this visitor. */
static void enqueue_mark(object_t *obj, bool owned, void *data) {
    (void)owned;
    mark_worklist_t *work = data;
    if (obj && obj->process == work->process && obj->vtbl->mark)
        obj->vtbl->mark(obj, &work->pending);
}

/** @brief Counts graph edges only, not root attempts or reconciled dead edges. */
static void enqueue_observed_edge(object_t *obj, bool owned, void *data) {
    mark_worklist_t *work = data;
    if (work->sample->edges != SIZE_MAX)
        ++work->sample->edges;
    enqueue_mark(obj, owned, data);
}

/** @brief Marks the thread's owned values and execution state. */
static void mark_thread_roots(thread_t *thread, mark_worklist_t *work) {
    /* The spawned callable is not on the operand stack. The worker takes ownership
       from this slot only after entering the process execution lock. */
    if (thread->start_function)
        enqueue_mark(thread->start_function, true, work);
    for (context_t *ctx = thread->context; ctx; ctx = ctx->previous) {
        enqueue_mark(ctx->data, true, work);
        if (ctx->call_receiver)
            enqueue_mark(ctx->call_receiver, true, work);
        if (ctx->arguments)
            enqueue_mark(ctx->arguments, true, work);
        if (ctx->module)
            visit_function_access_gc_edges(&ctx->access, enqueue_mark, work);
        if (ctx->pending_value)
            enqueue_mark(ctx->pending_value, true, work);
    }
    if (thread->exception.value)
        enqueue_mark(thread->exception.value, true, work);
    for (size_t index = 0; index < thread->data_stack->size; index++) {
        object_t *obj = thread->data_stack->objects[index];
        enqueue_mark(obj, true, work);
    }
}

/** @brief Marks all reachable objects in the process. */
static void mark_reachable_objects(process_t *proc, gc_pass_sample_t *sample) {
    mark_worklist_t work = {.process = proc, .sample = sample};
    gc_edge_visitor_t visit = sample ? enqueue_observed_edge : enqueue_mark;
    visit_module_file_gc_roots(proc, enqueue_mark, &work);
    visit_standalone_image_roots(proc, enqueue_mark, &work);
    for (size_t i = 0; i <= STANDARD_ERROR; ++i)
        enqueue_mark(proc->standard_streams[i], true, &work);
    if (proc->launch_directory)
        enqueue_mark(proc->launch_directory, true, &work);
    enqueue_mark(proc->current_process.arguments, true, &work);
    enqueue_mark(proc->process_proto.arguments, true, &work);
    for (size_t index = 0; index < proc->string_cache_size; index++) {
        if (proc->string_cache[index])
            enqueue_mark(proc->string_cache[index], true, &work);
    }
    for (size_t index = 0; index < proc->gc_roots_used; index++) {
        enqueue_mark(proc->gc_roots[index].object, true, &work);
    }
    thread_t *thread = proc->main_thread;
    if (thread) {
        do {
            mark_thread_roots(thread, &work);
            thread = thread->next;
        } while (thread != proc->main_thread);
    }
    while (work.pending) {
        object_t *obj = work.pending;
        object_t **link = obj->vtbl->gc_link(obj);
        work.pending = *link;
        *link = NULL;
        obj->vtbl->visit_gc_edges(obj, visit, &work);
    }
}

/**
 * @brief Sweeps all unreachable objects in the process.
 *
 * Iterates through all objects in the process and frees those that are unmarked (i.e.,
 * unreachable).
 */
static void sweep_unreachable_objects(process_t *proc) {
    object_t *last_live = NULL;
    object_t *obj = proc->objects.head;
    while (obj != NULL) {
        if (sweep_object(obj)) {
            obj = last_live ? last_live->next : proc->objects.head;
        } else {
            last_live = obj;
            obj = obj->next;
        }
    }
}

static size_t sum_payload(size_t a, size_t b) {
    return b > SIZE_MAX - a ? SIZE_MAX : a + b;
}

/** @brief Scoped live payload, not the allocator-wide total. */
gc_memory_sample_t gc_measure_memory(const process_t *proc) {
    gc_memory_sample_t sample = {
        .objects = proc->objects.size,
        .pooled_bytes = proc->pooled_bytes,
        .auxiliary_bytes = sum_payload(sum_payload(allocation_payload_size(proc->gc_roots),
                                                   allocation_payload_size(proc->string_cache)),
                                       standalone_image_cache_bytes(proc))};
    for (const object_t *obj = proc->objects.head; obj; obj = obj->next)
        if (obj->vtbl->gc_owned_payload)
            sample.active_bytes =
                sum_payload(sample.active_bytes, obj->vtbl->gc_owned_payload(obj));
    return sample;
}

/** @brief Performs garbage collection on the specified process. */
void collect_published_garbage(process_t *proc) {
    /* A reentrant request cannot inspect a partly finalized object graph or reuse its links.
       An ordinary collection can only start at a stable boundary. */
    if (proc->draining_releases || proc->destroying || proc->gc_collecting)
        return;
    resource_cleanup_batch_t cleanup = {0};
    if (proc->resource_cleanup_enabled)
        proc->destruction_batch = &cleanup;
    proc->gc_collecting = true;
    gc_stats_t *stats = proc->gc_statistics;
    bool pressure = proc->gc_pressure.pending;
    bool measure = stats || proc->gc_policy.enabled || pressure;
    gc_pass_sample_t sample;
    uint64_t started = 0;
    bool have_start = false;
    if (measure) {
        sample = (gc_pass_sample_t){.run_end = proc->gc_run_end_observation};
        have_start = stats && gc_statistics_now(&started);
        sample.before = gc_measure_memory(proc);
    }
    mark_reachable_objects(proc, stats ? &sample : NULL);
    /* Correct counts before sweep can free any edge target or clear its mark.
       Reconciliation must not run ordinary last-reference destruction. */
    for (object_t *obj = proc->objects.head; obj; obj = obj->next)
        reconcile_swept_edges(obj);
    sweep_unreachable_objects(proc);
    if (pressure)
        trim_process_object_pools(proc);
    if (measure) {
        sample.after = gc_measure_memory(proc);
        /* Collection leaves exactly the marked managed vertices in the active list. */
        sample.vertices = sample.after.objects;
        size_t before = sum_payload(sample.before.active_bytes, sample.before.pooled_bytes);
        size_t after = sum_payload(sample.after.active_bytes, sample.after.pooled_bytes);
        sample.freed_bytes = before >= after ? before - after : 0;
        if (pressure) {
            proc->gc_pressure.pending = false;
            proc->gc_pressure.attempts = sum_payload(proc->gc_pressure.attempts, 1);
            proc->gc_pressure.released_bytes = sample.freed_bytes;
        }
        uint64_t finished;
        sample.clock_valid = have_start && gc_statistics_now(&finished) && finished >= started;
        if (sample.clock_valid)
            sample.pause_ns = finished - started;
        if (stats)
            gc_statistics_record(stats, sample);
        gc_policy_collected(proc, sample.before.active_bytes, sample.after.active_bytes);
    }
    proc->destruction_batch = NULL;
    proc->gc_collecting = false;
    if (cleanup.head) {
        module_initializer_pause_t pause = {0};
        if (os_mutex_depth(proc->initialization_mutex) && !pause_module_initializer(proc, &pause))
            abort();
        size_t depth = process_execution_suspend(proc);
        drain_resource_cleanup_batch(&cleanup);
        process_execution_resume(proc, depth);
        resume_module_initializer(&pause);
    }
}

void collect_garbage(process_t *proc) {
    /* Only the session knows that every live executor published its roots.
       A raw collection request from a builtin may have unpublished C locals. */
    if (proc->resource_cleanup_enabled && proc->gc_session) {
        gc_session_request(proc->gc_session);
        return;
    }
    collect_published_garbage(proc);
}

gc_root_handle_t register_gc_root(process_t *proc, object_t *obj) {
    if (!proc || !obj || (obj->process && obj->process != proc) || proc->destroying
        || proc->draining_releases || proc->gc_collecting)
        return (gc_root_handle_t){0};
    /* Never allow a stale token to alias a slot reused after serial wrap. */
    if (proc->gc_root_serial == UINT64_MAX)
        abort();
    /* Validate the strong count before changing any slot or free-list bookkeeping. */
    INCREF(obj);
    size_t index;
    if (proc->gc_roots_free) {
        index = proc->gc_roots_free - 1;
        proc->gc_roots_free = proc->gc_roots[index].next_free;
    } else {
        if (proc->gc_roots_used == proc->gc_roots_capacity) {
            size_t capacity =
                proc->gc_roots_capacity ? allocation_size_multiply(proc->gc_roots_capacity, 2) : 8;
            gc_root_slot_t *slots = ALLOC(allocation_size_multiply(capacity, sizeof(*slots)));
            if (proc->gc_roots_used)
                memcpy(slots, proc->gc_roots, proc->gc_roots_used * sizeof(*slots));
            FREE(proc->gc_roots);
            proc->gc_roots = slots;
            proc->gc_roots_capacity = capacity;
        }
        index = proc->gc_roots_used++;
    }
    uint64_t serial = ++proc->gc_root_serial;
    proc->gc_roots[index] = (gc_root_slot_t){obj, serial, 0};
    ++proc->gc_roots_size;
    return (gc_root_handle_t){proc->id, serial, index};
}

/** @brief Invalidate first: release callbacks cannot remove the same slot twice. */
static void drop_root_slot(process_t *proc, size_t index) {
    object_t *obj = proc->gc_roots[index].object;
    proc->gc_roots[index] = (gc_root_slot_t){.next_free = proc->gc_roots_free};
    proc->gc_roots_free = index + 1;
    --proc->gc_roots_size;
    DECREF(obj);
}

bool unregister_gc_root(process_t *proc, gc_root_handle_t handle) {
    if (!proc || proc->gc_collecting || !handle.serial || proc->id != handle.process_id
        || handle.index >= proc->gc_roots_used)
        return false;
    gc_root_slot_t *slot = &proc->gc_roots[handle.index];
    if (!slot->object || slot->serial != handle.serial)
        return false;
    drop_root_slot(proc, handle.index);
    return true;
}

void clear_gc_roots(process_t *proc) {
    assert(proc->destroying);
    for (size_t index = 0; index < proc->gc_roots_used; ++index)
        if (proc->gc_roots[index].object)
            drop_root_slot(proc, index);
    assert(!proc->gc_roots_size);
    FREE(proc->gc_roots);
    proc->gc_roots = NULL;
    proc->gc_roots_used = proc->gc_roots_capacity = proc->gc_roots_free = 0;
}

void leave_gc_root_scope(gc_root_scope_t *scope) {
    if (!scope || !scope->process)
        return;
    process_t *process = scope->process;
    gc_root_handle_t *handles = scope->handles;
    size_t count = scope->count;
    *scope = (gc_root_scope_t){0};
    while (count)
        if (!unregister_gc_root(process, handles[--count]))
            abort();
    FREE(handles);
}

bool enter_gc_root_scope(gc_root_scope_t *scope,
                         process_t *process,
                         object_t *const *values,
                         size_t count) {
    if (!scope || scope->process || scope->handles || scope->count || !process || (count && !values)
        || process->destroying || process->gc_collecting || process->draining_releases)
        return false;
    gc_root_scope_t pending = {.process = process};
    if (count)
        pending.handles = ALLOC(allocation_size_multiply(count, sizeof(*pending.handles)));
    for (; pending.count < count; ++pending.count) {
        pending.handles[pending.count] = register_gc_root(process, values[pending.count]);
        if (!pending.handles[pending.count].serial) {
            leave_gc_root_scope(&pending);
            return false;
        }
    }
    *scope = pending;
    return true;
}
