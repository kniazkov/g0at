/**
 * @file gc_dispatch_probe.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercises GC admission in the test build of the bytecode dispatcher.
 *
 * Only vm.c includes this implementation, after declaring its private execution state.
 */
#pragma once

#include "gc_admission.h"
#include "gc_admission_testing.h"
#include "lib/memory/allocate.h"

#include <assert.h>
#include <stdlib.h>

bool gc_test_publish_park(thread_t *thread, object_t *value, gc_test_park_t *park) {
    return gc_test_publish_park_values(thread, (object_array_t){&value, 1}, park);
}

bool gc_test_publish_park_values(thread_t *thread, object_array_t values, gc_test_park_t *park) {
    if (!thread || !park || park->thread || !values.size || !values.items
        || values.size > SIZE_MAX / sizeof(gc_root_handle_t))
        return false;
    process_t *proc = thread->process;
    if (os_mutex_depth(proc->execution_mutex) != 1 || !proc->execution
        || !proc->execution->gc_request || !proc->execution->gc_request->published_workers
        || !proc->execution->gc_session.process || !thread->program_worker || thread->finished
        || thread->initialization_depth || thread->native_status || thread->waiting_for
        || (thread->exception.value && !object_belongs_to_process(proc, thread->exception.value))
        || !objects_belong_to_process(proc, values))
        return false;
    for (gc_test_park_t *item = proc->execution->gc_parks; item; item = item->next)
        if (item->thread == thread)
            return false;
    gc_root_handle_t *roots = ALLOC(values.size * sizeof(*roots));
    for (size_t i = 0; i < values.size; ++i) {
        roots[i] = register_gc_root(proc, values.items[i]);
        if (!roots[i].serial) {
            while (i)
                unregister_gc_root(proc, roots[--i]);
            FREE(roots);
            return false;
        }
    }
    *park = (gc_test_park_t){.thread = thread,
                             .next = proc->execution->gc_parks,
                             .roots = roots,
                             .root_count = values.size};
    if (!gc_participant_enter(&proc->execution->gc_session, thread, &park->participant)) {
        for (size_t i = 0; i < values.size; ++i)
            unregister_gc_root(proc, roots[i]);
        FREE(roots);
        *park = (gc_test_park_t){0};
        return false;
    }
    if (!gc_participant_publish(&park->participant))
        abort();
    proc->execution->gc_parks = park;
    return true;
}

bool gc_test_resume(thread_t *thread, gc_test_park_t *park) {
    if (!thread || !park || park->thread != thread)
        return false;
    process_t *proc = thread->process;
    if (os_mutex_depth(proc->execution_mutex) != 1 || !proc->execution)
        return false;
    gc_test_park_t **link = &proc->execution->gc_parks;
    while (*link && *link != park)
        link = &(*link)->next;
    if (!*link)
        return false;
    /* Withdraw common protocol publication before releasing any root or resuming mutation. */
    if (!gc_participant_withdraw(&park->participant) || !gc_participant_leave(&park->participant))
        abort();
    *link = park->next;
    bool removed = true;
    for (size_t i = 0; i < park->root_count; ++i)
        removed = unregister_gc_root(proc, park->roots[i]) && removed;
    FREE(park->roots);
    *park = (gc_test_park_t){0};
    return removed;
}

/** @brief One reviewed boundary; never wait, release a lock, or inspect uncommitted operands. */
static void test_post_array_gc(runtime_t *runtime,
                               thread_t *thread,
                               bool outer,
                               instruction_t instruction,
                               bool continues) {
    gc_dispatch_test_t *request = runtime->gc_test;
    if (!request || instruction.opcode != ARRAY || request->collected
        || (request->attempted && !request->retry_deferred))
        return;
    bool first_attempt = !request->attempted;
    request->attempted = true;
    process_t *process = thread->process;
    bool provenance = outer && runtime->gc_dispatch_depth == 1
                      && thread->context == runtime->gc_entry_context && !runtime->files;
    context_t *context = thread->context;
    gc_admission_boundary_t boundary = {
        .origin = provenance ? GC_DISPATCH_STANDALONE_OUTER : GC_DISPATCH_UNPROVEN,
        .opcode = instruction.opcode,
        .dispatch_continues = continues && !runtime->status,
        .ordinary_flow = context->control_flow == FLOW_NORMAL
                         && context->pending_flow == FLOW_NORMAL && !context->pending_value
                         && !context->init_snapshot && !context->file_initialization_boundary,
        /* exec_ARRAY has released temporary element owners, pushed its result and advanced PC. */
        .transfers_published = provenance && continues,
        .no_worker_started = process->execution && !process->execution->first_worker,
        .no_other_clients = request->exclusive_model_client,
    };
    struct vm_execution_t *execution = process->execution;
    if (!execution->gc_session.process)
        return;
    if (first_attempt && !gc_session_request(&execution->gc_session))
        abort();
    /* Site evidence certifies this C frame only. The common protocol decides whether
       every other model thread has published; no separate parked-worker census. */
    bool published = gc_admission_allows_mutator(thread, boundary);
    if (published && !gc_participant_publish(&execution->gc_main))
        abort();
    request->collected = gc_session_poll(&execution->gc_session) == GC_COLLECTED;
    if (published && !gc_participant_withdraw(&execution->gc_main))
        abort();
}

static void gc_test_assert_unparked(thread_t *thread) {
    for (gc_test_park_t *park = thread->process->execution->gc_parks; park; park = park->next)
        assert(park->thread != thread);
}

/** The probe owns its session. A nonexclusive request exercises refusal without starting one. */
static void
gc_test_begin_run(process_t *proc, struct vm_execution_t *execution, gc_dispatch_test_t *request) {
    execution->gc_request = request;
    if (!request->exclusive_model_client)
        return;
    if (!gc_session_begin(&execution->gc_session, proc, true)
        || !gc_participant_enter(&execution->gc_session, proc->main_thread, &execution->gc_main))
        abort();
}

static void gc_test_finish_run(const struct vm_execution_t *execution) {
    gc_dispatch_test_t *request = execution->gc_request;
    if (request) {
        request->requests = execution->gc_session.requests;
        request->refusals = execution->gc_session.refusals;
        request->collections = execution->gc_session.collections;
    }
    if (execution->gc_parks)
        abort();
}

static int run_standalone(process_t *proc, bytecode_t *code, gc_dispatch_test_t *request);

int run(process_t *proc, bytecode_t *code) {
    return run_standalone(proc, code, NULL);
}

int run_with_gc_dispatch_test(process_t *proc, bytecode_t *code, gc_dispatch_test_t *request) {
    if (request) {
        request->attempted = false;
        request->collected = false;
        request->requests = request->refusals = request->collections = 0;
    }
    return run_standalone(proc, code, request);
}
