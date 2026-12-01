# Native cleanup at an ordinary bytecode boundary

[Русский](../ru/resource-bytecode-boundary.md)

This implements the ordinary bytecode part of #711, on top of
[shared native resource control](resource-control.md). The resource owner is a
**test-only** instrumented model array. No stream prototype or public resource API
is enabled. Reviewed native CALL drivers are covered below; other native paths, nested
builtin/host calls and initialization remain #712; sweep, process teardown and dependency cascades remain #708.

## Where cleanup happens

`execute_runtime_instruction` opens a stack-owned `resource_release_scope_t` before
calling an opcode executor. The current scope is OS-thread-local: a different
worker cannot append to it when the first worker releases the model lock. Every
instruction creates a scope, including excluded entries, so an unreviewed nested
executor cannot borrow its enclosing executor's permission. Nested scopes are excluded unless the reviewed native driver explicitly suspends
its empty outer scope. The process pointer only validates scope ownership; no process-global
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

## Protocol and collection policy

`configure_resource_cleanup(process, true, true)` enables the root-publication
protocol independently of automatic collection policy and forced-boundary tests.
It must be called under the execution lock while idle. Enabling promises exclusive
host ownership on every run: external managed references must be registered roots.
An unlocked call, an active VM/session, destruction/collection/release cascade, or
an enable request without that promise is rejected without changing configuration.
Disabling while idle does not require the enabling promise.

The flag is off by default. When enabled, VM entry creates a session and participants
for the main thread and workers even if both `gc_policy.enabled` and
`gc_force_boundaries` are false. Resource scopes require this explicit opt-in.
Publication makes a collection safe; it does not request one. The flag does not
change collection thresholds or policy, and does not add forced collections.
Explicit requests can still be serviced while cleanup waits. The existing final
end-of-run collection is unchanged.

The owner remains test-only. Backend failures and other native entries, startup/nested builtin calls,
recursive host frames and initializer lock ownership still require #721/#717/#718;
sweep/teardown remains #708. Enabling the protocol does not admit those paths.
Unsupported owner sweep/teardown is asserted in the fixture. The legacy standalone
GC-dispatch probe continues to own its independent session and does not enable
resource scopes.

## Executable checks

`test/src/component/resource_boundary_testing.c` supplies a native callback gated by
an OS condition variable. The main callback can finish only after a real Goat worker
executes a loop, completes more than ten GC passes in the collecting modes, drains its own independent resource
and signals permission. No sleeps or timing assumptions are used. All close callbacks
assert the execution mutex is not held by their OS thread. Last-reference destructors
assert the opposite and verify that detach did not execute close.

Eight scenarios, each in three modes (24 tests), cover ordinary/nested return with a live array result, returned and
externally saved owners, explicit/repeated/automatic close, nested exception unwind,
finally and an uncaught array exception. The callback always returns an error; original
values survive the intervening collections. Test registry pointers deliberately do
not act as GC roots. Every resource closes/disposes once, no owner reaches teardown,
and Debug checks the allocation baseline. CTest checks empty stdout/stderr and bounds
the test duration. Forced mode collects at reviewed boundaries; manual mode keeps
automatic/forced GC disabled and issues explicit requests from the worker. Passive
mode issues no requests and asserts zero runtime collections through cleanup and
the worker loop. Manual mode also asserts zero collections before its first request. The `resource-boundary` label runs in existing Linux/Windows
Debug/Release and sanitizer jobs.

```sh
ctest --test-dir build --output-on-failure -L resource-boundary
```

## Reviewed native CALL drivers (#720)

Before invoking a continuation, `dynamic_call_impl` has registered the callable as
an explicit root, captured actual arguments in the installed frame, and retained
the receiver through that frame. CALL/CALLM also register their C owners. The
driver itself holds only scalar instruction/status values; its frame is in the
traced context chain until return/unwind.

Only with an unblocked participant, no initializer, one execution-lock level and
an admitted **empty** enclosing scope may the driver pause that scope. Inner VM
instructions then own independent batches, using the same publication/drain barrier.
This covers native-to-native and native-to-VM helpers. The outer scope is restored
immediately after the driver returns, before frame teardown or exception propagation.
Nested arbitrary host/builtin entries cannot borrow this permission. An outer batch
already containing tasks is not moved or drained early; that entry stays excluded.

This is not admission of backend failure/cancellation, invalid descriptors or PCs,
premature driver exits, or scalar fallback/retry. Their cleanup ownership and worker
liveness remain #721. Startup and module initialization remain #717/#718. Resource
owners are still test-only and these unsupported paths must not be used with them.

Forty additional tests bind real continuation ABI drivers: ten scenarios in native
and mixed VM/native modes, with forced or explicitly requested GC. Besides the eight
cases above, method calls retain receiver/argument data and an operation lease outlives
the model owner. Every case verifies native entry counters, delayed close, peer progress,
independent peer cleanup and single close/dispose. These are ABI fixture drivers,
not generated machine-code artifacts. Existing native continuation regressions
are run separately to check frame and GC protocol behavior.
