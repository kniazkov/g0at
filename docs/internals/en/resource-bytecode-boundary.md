# Native cleanup at an ordinary bytecode boundary

[Русский](../ru/resource-bytecode-boundary.md)

This implements the ordinary bytecode part of #711, on top of
[shared native resource control](resource-control.md). The resource owner is a
**test-only** instrumented model array. No stream prototype or public resource API
is enabled. Native execution, nested builtin/host calls and initialization remain
#712; sweep, process teardown and dependency cascades remain #708.

## Where cleanup happens

`execute_runtime_instruction` opens a stack-owned `resource_release_scope_t` before
calling an opcode executor. The current scope is OS-thread-local: a different
worker cannot append to it when the first worker releases the model lock. Every
instruction creates a scope, including excluded entries, so an unreviewed nested
executor cannot borrow its enclosing executor's permission. Nested scopes are not
admitted yet. The process pointer only validates scope ownership; no process-global
cleanup queue is used.

The test owner's last-reference destructor calls `release_model_resource`. It
clears the native owner pointer and releases that reference into the current batch.
It does not close, allocate, wait or release the execution lock. The ordinary model
release queue finishes the entire destruction cascade first. The generic scope
API refuses use outside an admitted executor, during collection or during teardown;
a release through such an unsupported path terminates instead of silently doing I/O.

When the opcode executor returns, the VM detaches its batch and restores the previous
scope. At this point RETURN has placed the result on the thread stack; handled THROW
has placed its value on the handler stack; FINALLY retains the pending transfer in
a traced context; an uncaught exception belongs to `thread->exception`. No managed
C local in the opcode executor survives this return. The batch contains only native
records, never model pointers.

Before draining a nonempty batch, the VM verifies an admitted outer instruction,
zero initializer depth, one execution-lock level and an unblocked GC participant.
A nonzero runtime status is admitted here only with a published thread exception;
backend failure is excluded. It publishes that participant, suspends the execution
lock, drains **only this detached batch**, reacquires the same lock depth and
withdraws publication. Only then can the caller's/handler's next instruction execute.
There is no scan for local streams and no file-specific close in RETURN.

A close error is silent and final; it cannot replace a pending Goat exception.
Closing can block indefinitely, but the other workers can execute and collect while
this participant remains published. A saved/returned model owner prevents the last
native reference from disappearing and therefore remains open. Explicit close uses
the same batch and the native record's one-winner arbitration.

## Current admission limit

The boundary requires the existing GC participant protocol, currently created when
runtime GC policy or forced-boundary testing is enabled. The test fixture explicitly
enables forced boundaries with exclusive host ownership. It does not turn optional
GC on for arbitrary hosts or publish unregistered host references. There are no
production resource types using this partial API. Completing the remaining paths,
including runtime configurations without a participant, is required before enabling
user-facing resources. Unsupported owner sweep/teardown is asserted in the fixture.

## Executable checks

`test/src/component/resource_boundary_testing.c` supplies a native callback gated by
an OS condition variable. The main callback can finish only after a real Goat worker
executes a loop, completes more than ten GC passes, drains its own independent resource
and signals permission. No sleeps or timing assumptions are used. All close callbacks
assert the execution mutex is not held by their OS thread. Last-reference destructors
assert the opposite and verify that detach did not execute close.

Eight scenarios cover ordinary/nested return with a live array result, returned and
externally saved owners, explicit/repeated/automatic close, nested exception unwind,
finally and an uncaught array exception. The callback always returns an error; original
values survive the intervening collections. Test registry pointers deliberately do
not act as GC roots. Every resource closes/disposes once, no owner reaches teardown,
and Debug checks the allocation baseline. CTest checks empty stdout/stderr and bounds
the test duration. The `resource-boundary` label runs in existing Linux/Windows
Debug/Release and sanitizer jobs.

```sh
ctest --test-dir build --output-on-failure -L resource-boundary
```
