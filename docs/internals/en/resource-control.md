# Shared native resource control

[Русский](../ru/resource-control.md)

`lib/resources/resource_control.h` builds on [cleanup batches](resource-cleanup-batches.md).
It owns native payload, a reserved cleanup task, reference count, operation mutex,
condition variable and the immutable result of one close attempt. No Goat objects,
GC roots or VM callbacks are stored here. VM integration is tracked separately in
#711 and #712; sweep and teardown remain in #708. This API alone does not establish
a safe VM boundary or guarantee close before a Goat caller resumes.

## Ownership and states

Creation returns one reference, or NULL if callbacks/synchronization setup fail;
on failure payload remains with the caller. Reserve the record before acquiring
an external resource. Its callbacks must also handle failed acquisition. Allocation
failure follows the allocator's fatal policy. Retain requires an already owned
reference; callers cannot recover ownership from a stale pointer.

| Event | State and ownership |
| --- | --- |
| Create | OPEN; one owner, reserved task |
| Begin operation | OPEN checked under mutex; lease holds mutex and another reference |
| Request close | Atomic OPEN → CLOSING; winner queues the task with its own reference |
| Last open reference released | Transfers ownership to the reserved task and queues it |
| Drain winning batch | Waits for operation mutex, calls close once, publishes CLOSED and status |
| Last closed reference released | Disposes payload and frees synchronization and control storage |

Requesting close rejects new operations immediately. An operation already admitted
can finish; its lease protects native state even after the model owner disappears.
End clears the lease, unlocks, then releases its reference. End must run on the same
OS thread as begin. Leases are unique, initially zero, and cannot be copied.
Operations on a record are serialized; recursive operations are unsupported.

A failed close is final too. The native status is retained until the last owner is
released. No retry, resurrection or diagnostics occur. Dispose only reclaims native
memory and must not block, perform I/O or call model code: the last reference may
be released at a model destruction boundary. Close must return normally and must
not reenter this record or the model. Native callbacks cannot throw Goat exceptions.

## Batches and locks

Each executor owns/serializes its batch. Concurrent close requests may use distinct
batches: only the CAS winner touches the reserved task. Losing callers neither queue
nor close again. Every queue must eventually be drained; dropping it leaks its task
and pinned resource. No worker or global queue is introduced.

Request/release do not wait for the operation mutex or perform blocking I/O. Begin,
drain and wait can block and must run outside execution locks and other resource
locks. `wait_resource_closed` requires an owned reference: it returns false while
open without changing status, otherwise waits for completion and returns the original
status. Another executor must drain the winning batch; waiting on one's own undrained
batch deadlocks. There is no bounded completion promise. Every waiter owns a reference,
so condition storage cannot disappear underneath it.

Tests in `test/src/component/resource_control_testing.c` cover retained owners,
last-owner release during an operation, zero-allocation detach, two OS threads
racing close with separate batches, active-operation exclusion, completion waiters,
closed-state rejection and failed close. Race cases run 100 times. CTest enforces
empty stdout/stderr and a timeout; Debug allocation accounting checks the baseline.
The `resource-control` label is included in Linux/Windows Debug/Release and sanitizer
CI selections. Run `ctest --test-dir build --output-on-failure -L resource-control`.
