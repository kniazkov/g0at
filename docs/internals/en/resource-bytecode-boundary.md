# Native cleanup at an ordinary bytecode boundary

[Русский](../ru/resource-bytecode-boundary.md)

The sections below follow the implementation from ordinary bytecode (#711)
through native calls and module initialization (#712) to sweep and shutdown (#708).
Each section describes the boundaries admitted at that stage. The tests use
instrumented arrays as owners of the [native resource control](resource-control.md).

## Where cleanup happens

`execute_runtime_instruction` opens a stack-owned `resource_release_scope_t` before
calling an opcode executor. The current scope is OS-thread-local: a different
worker cannot append to it when the first worker releases the model lock. Every
instruction creates a scope, including excluded entries, so an unreviewed nested
executor cannot borrow its enclosing executor's permission. Nested scopes are excluded unless the reviewed native driver explicitly suspends
its outer scope. The process pointer only validates scope ownership; no process-global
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
A nonzero runtime status is admitted with a traced thread exception or a terminal
native failure/cancellation, after the executor and its frame teardown have returned. It publishes that participant, suspends the execution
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

The owner remains test-only. Nested builtin calls, recursive host frames and initializer lock ownership
still require #728/#718;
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
an admitted enclosing scope may the driver pause that scope. Inner VM
instructions then own independent batches, using the same publication/drain barrier.
This covers native-to-native and native-to-VM helpers. The outer scope is restored
immediately after the driver returns, before frame teardown or exception propagation.
Nested arbitrary host/builtin entries cannot borrow this permission. An outer batch
already containing tasks is neither moved nor drained early; it remains owned by
the suspended CALL until that executor returns.

Terminal failures, pending outer packages and scalar fallback/retry are covered below. Worker startup is covered below; nested builtin and module initialization remain #728/#718. Resource
owners are still test-only and these unsupported paths must not be used with them.

Forty additional tests bind real continuation ABI drivers: ten scenarios in native
and mixed VM/native modes, with forced or explicitly requested GC. Besides the eight
cases above, method calls retain receiver/argument data and an operation lease outlives
the model owner. Every case verifies native entry counters, delayed close, peer progress,
independent peer cleanup and single close/dispose. These are ABI fixture drivers,
not generated machine-code artifacts. Existing native continuation regressions
are run separately to check frame and GC protocol behavior.

## Terminal continuation cleanup (#723)

A native failure or host cancellation can destroy a live continuation frame and
queue its resource in the restored outer CALL scope. Once that full executor
returns, the same admitted boundary now drains this package even with `native_failed`
or `exit_requested` set. It publishes roots and releases the execution mutex exactly
as for an ordinary return. Nested failed drivers restore their scopes before frame
teardown. Cleanup never replays the body, clears terminal status, or replaces an
existing exception/exit code with the close callback's error.

Global stop remains global stop: Goat workers stop executing and the GC protocol
continues to defer collection. Publication is still required; stop is not a reason
to infer root safety. Native cleanup may wait for an external device/OS peer and
has no time bound. It must not depend on another instruction in this stopped Goat
process. Cleanup does not restart workers or add a background shutdown service.
Resources still owned by stopped worker frames are part of the separate teardown
work (#708), not evidence that arbitrary process shutdown is already supported.

Thirty tests in `resource_native_failure_testing.c` cover ten failures with a local
owner, a registered external model owner, or a retained native operation. They include
FAILED, BAD_REQUEST, invalid PC/next/outcome, premature COMPLETE, a pending exception,
host cancellation with/without backend failure, and a descriptor fault injected after
binding. Nested frames unwind once; an independent OS observer obtains the model
lock during delayed close and verifies publication and terminal GC refusal. Kept
owners/operations defer their last release until after run; the fixture explicitly
releases them outside the run, without enabling general host reentry. Root counts,
context, call scopes, status, silent one-shot close/dispose and memory balance are checked.

## Pending outer CALL packages and scalar audit (#724)

Pausing a scope changes only the OS-thread-local current pointer. A pending package
contains native records, so retaining it in the suspended C frame adds no hidden GC
roots. The reviewed CALL already roots its managed callable/receiver/actual arguments.
Inner instructions cannot borrow, append to or drain this package. Each completes its
own package before its dependent caller/handler proceeds. On resumption, releases
from native frame teardown append to the restored outer package; only after the full
outer executor returns is that package detached and drained, before its caller resumes.

This defines two distinct orders. A resource released by an inner RETURN or nested
CALL completes before the pending outer package. A resource released while dismantling
the outer native frame after an exception belongs to that restored package and follows
its earlier tasks in FIFO order. No early drain is inserted into argument capture or
frame creation. A retained model owner or native operation delays its own last native
reference as before. Stop/error paths use the same ownership rule and #723 semantics.

The 18 pending-package tests inject a preallocated obligation from a test argument's
reference increment during real `dynamic_call_impl` argument capture. They preserve
the actual function vtable and CALL root wrapper. Return, method receiver, active
operation, returned/external owner, nested/direct exception and uncaught exception check both orders under
forced/manual GC while a Goat peer drains an independent resource. Four more pending
cases cover terminal failure, cancellation, cancellation/backend failure and descriptor
rejection with the independent OS observer.

### Native-path audit

| Path | Ownership and replay rule | Evidence / remaining boundary |
| --- | --- | --- |
| Reviewed CALL/CALLM continuation, including pending package | Rooted frame/arguments; independent inner scopes; restored outer FIFO | `resource_boundary_testing`, including pending methods and exceptions |
| Failed/invalid/early continuation, host cancellation | Frame teardown queues into restored scope; stop does not restart workers | `resource_native_failure_testing`, including pending packages |
| Scalar v2 success and result aliases | Adapter owns ABI data, no model resource value; outer CALL owns cleanup | `gc_scalar_native_testing` resource mode: alias, substring, copy |
| Scalar terminal status / host exception | Adapter/body is never replayed; pending package completes once | Resource-mode failure, host-exception, host-bad-status; native/body counters |
| Scalar pure RESOURCE_LIMIT retry | One entered adapter, then one VM body; CALL package completes before VM body | Resource-mode retry counts adapter/body/close; descendants remain native-disabled |
| Scalar incompatible array or method receiver | Adapter is not entered; original arguments go to VM | Resource-mode fallback-array/fallback-method: zero native entries, one VM body |
| Module native FALLBACK | Missing binding/guard, incompatible actual value, optional unavailable native or pre-entry stack refusal selects VM | `module_native.c`; existing module-dispatch non-scalar fallback and actual-vector cases |
| Module native RETRY / ERROR | Only PURE_RETRY with a matching purity proof and no host exception/stop may retry; post-entry errors never replay | `module_native.c`; module-dispatch pure-retry-once/effects and status cases |
| Worker startup CALL | Own scope through callback return, argument/callable release, before VM continuation/completion | #727, startup tests below |
| Reviewed builtin callback | Explicit C roots, separate entry/instruction/final packages, preserved outer frame | #734 callback tests |
| Unreviewed builtin, host reentry, initialization | No callback admission | #718 / fail-closed guards |
| Owner sweep, stopped worker frames, process teardown, cascades | Still unsupported for the test model owner | #708 |

Scalar and module ABIs have scalar/string representations, not stream/array resource
handles. Converting unsupported managed arguments falls back before entry; it does
not transfer resource ownership to an adapter. Native string allocations and decoded
results keep their existing call-local ownership. Seven scalar resource tests enqueue
native-only cleanup through a private test probe while the admitted CALL is suspended;
this is instrumentation, not a new ABI host service. Two fallback tests verify argument
and receiver rejection. Module fallback/retry policy is audited and regression-tested,
not widened. Model resources remain test-only until #717/#718/#708 are complete.

## Worker startup CALL boundary (#727)

`program_thread_entry` now owns a resource scope before the first instruction. It
requires the explicit resource opt-in, an unblocked runtime participant, no initializer
and exactly one execution-lock level. This scope encloses the full bootstrap
`call_with_gc_scope` and the final release of the startup callable. A native driver
may suspend it under the same reviewed root proof as an ordinary CALL.

For a builtin, `static_call` has returned before the scope detaches: its C argument
array and temporary roots have been released, and the result is on the thread stack
or the exception belongs to the thread. After unblocking its participant, bootstrap
uses the same publication/drain helper as the instruction executor. Its detached
package finishes before executing the VM body or marking the worker finished. Thus
join cannot observe completion before cleanup. Pending C locals inside an arbitrary
builtin still receive no permission to run nested cleanup; that audit remains #728.

Twenty-seven startup tests cover seven builtin cases (return, exception, released
argument, argument/exception, external owner, active operation, repeated explicit close)
and native return/exception, each with forced, manually requested, or passive GC.
An independent Goat peer runs and closes its own resource during the delayed close.
The resource worker remains unfinished until close completes; values survive and
call scopes/root counts are restored. An explicitly registered external test owner
survives worker completion and is later released at an ordinary builtin boundary.
The tests neither discard worker completion ownership early nor enable model-owner
sweep/teardown. Abandoned startup arguments or resources still held by stopped worker
frames remain the teardown work in #708. Module/recursive host entry remains #718.

## Builtin reentry audit (#728, #730)

At the start of #728, there is **no general synchronous builtin-to-Goat callback
bridge**. `call_object` is not such a bridge: a VM function installs a context for
later dispatch, while a native continuation can complete synchronously. `run` and
`run_module_file` reject an already active execution/session. Calling either from
a builtin does not provide a nested executor. A new explicit bridge is tracked in
#731; this audit does not enable one or complete #728/#717.

The reviewed set is the explicit list in `call_with_gc_scope` in `src/vm/vm.c`.
For every entry, that wrapper roots the callable and optional receiver. For a
reviewed builtin, `static_call` in `src/model/function.c` additionally roots **all
actual arguments**, including extras, after popping them from the operand stack.
These roots do not cover arbitrary additional values created in a builtin's C frame.

| Entry | Live C state and existing proof | Synchronous Goat callback? |
| --- | --- | --- |
| Dynamic function (function access record) | Captured arguments and context chain; callable root; continuation driver has no additional managed locals | Reviewed native PC driver only; ordinary VM entry installs a context |
| `join` | One actual argument, explicit join root; result/exception belongs to worker until transferred | Waits for another worker, not nested execution on this C stack |
| `print`, `println`, `input` | Rooted arguments; I/O wait protocol; native text buffers, input result created after wait | No |
| `str`, `format`, Array `toString` | Rooted input graph; observation may wait for module state; C rendering runs under model lock | No user Goat `str` callback is dispatched by this path |
| `clone`, `flat` | Rooted source during copy preflight; materialization under model lock | No |
| StringBuilder `append` | Rooted receiver and input; storage reacquired after observation wait; native string snapshot | No |
| Operator handler | VM scheduling or native function dispatch; builtin operator adapter roots receiver/arguments | Not a general builtin callback bridge |
| Module observation/initialization | Separate reviewed module wait/initializer protocol | Initialization remains #718 |
| Arbitrary builtin | No CALL wait participant; additional C values are not automatically roots | No new admission |

An arbitrary builtin may enqueue native cleanup into its **enclosing instruction's**
package. That does not grant permission to suspend that package or run an inner
cleanup boundary. `enter_resource_release_scope` masks the outer scope, even if
its caller requests admission. With the nested scope current, both batch borrowing
and `pause_resource_release_scope` refuse. The outer pending package remains intact
until the full instruction returns. Direct calls to low-level model APIs must not
be mistaken for a reviewed nested executor: the scope API is internal, not an
authorization mechanism for arbitrary C code.

Six `core.resource_reentry` tests cover return/exception with forced, manually
requested and passive GC. A real unreviewed builtin holds `[42]` only in C, queues
a native close returning an error, then enters a nested scope and attempts recursive
`run`. The tests require refusal, unchanged context/PC/operand stack, blocked count,
lock depth and roots, no collection of the live C value, no stealing/draining the
outer package, and the original `[42]` result/exception. Close/dispose happen once,
without output, after the builtin returns and outside the execution lock. These are
negative admission tests; delayed inner close with a running Goat peer, retained
owners and active operations are the positive callback acceptance work in #731.

The future bridge must explicitly protect every live external C value, preserve the
caller context/PC/operands and pending exception, drive both VM and native callees
to completion, and isolate inner cleanup from the suspended outer package. No
builtin may inherit this permission merely because a surrounding CALL is reviewed.

### C-frame root scope (#733)

`gc_root_scope_t` registers an explicit vector of live C values, retaining each
occurrence independently. A failed registration rolls back earlier registrations;
a live scope cannot be entered twice. Nested scopes have independent lifetimes.
Leaving resets the scope and releases roots in reverse order. The process must
outlive the scope; use the model lock or exclusive idle ownership, never leave
during collection. Allocation failure follows the existing fatal allocator policy.
`static_call` uses this scope for all actual arguments of reviewed builtins.
Temporary values created by the builtin still need explicit registration. This is
root ownership only: it does not publish a participant, release a lock, or permit
nested execution. The synchronous executor and positive callback acceptance are described below
in #734. Tests collect with only scoped ownership, then release one of two nested
scopes and collect again; duplicate/static roots, rollback on NULL/foreign values,
repeat entry/leave and empty scopes are covered.

## Synchronous reviewed builtin callbacks (#734)

`vm_call_callback` is an internal synchronous bridge, not a reentrant `run`.
A builtin descriptor must explicitly set `reviewed_callback`. CALL/CALLM/bootstrap
then roots its callable, receiver and all actual arguments; `static_call` grants
permission only for that builtin's dynamic extent. The builtin supplies every
additional live managed C value to the bridge (or independently registers it).
No production builtin opts in yet. Unreviewed callees cannot inherit permission.

The bridge requires resource opt-in, an admitted outer cleanup scope, and an
unpublished participant blocked exactly once. Execution-lock depth must be one plus
only the reviewed initializer wrappers (extended in #743 below).
It roots the callback, receiver, arguments, extra C values and displaced exception
before pausing the outer scope. It creates a separate entry package, invokes the
ordinary call wrapper, and drives VM instructions until the original caller returns.
Native/scalar dispatch follows the existing ordinary call rules. The VM callee's
exception boundary prevents unwinding into the live external C frame; inner handlers
and finally blocks retain their ordinary behavior. While pumping VM instructions,
the external CALL participant is hidden from raw model/operator calls.

Each inner instruction drains its own package before proceeding. The final package
covers callback failure unwinding and operand cleanup. Returned value and exception
are explicitly rooted during this drain. Caller context, PC, operand prefix, instruction
arguments and previous exception are restored before returning; the original blocked
state and outer package are restored, never merged or drained by the callback.
The caller receives either an owned value or an owned exception (including trace).
It must transfer/release that ownership. Failure/refusal is not a request to replay.
Host cancellation and terminal native status retain the process stop semantics.

Ninety callback tests cover ten cases across VM/native/mixed dispatch and
forced/manual/passive GC: return, recursively nested callback, retained/external owner,
explicit repeated close, exception, finally, uncaught exception, active operation and
method receiver/actual argument. They keep a C-only array and a displaced exception
alive, retain a pending outer native task, and assert restored context/PC/lock/block
state. During a delayed resource close, a real Goat peer executes, requests GC and
closes an independent resource. Close errors stay silent; native tasks close/dispose
once; final root and memory counts balance. The unreviewed builtin fixture additionally
checks bridge refusal. Startup admission remains #727; initializer/recursive host
entry remains #718 and model owner sweep/teardown remains #708.

## Direct module entry (#737)

The direct launch gate (`initialize_module_file_direct`) adds one execution-lock
level but does not acquire the initializer mutex. Previously that extra level
prevented ordinary resource cleanup even though direct launch is program execution.
With resource cleanup opted in, `execute_module_file` now removes precisely this
known recursion level for a reviewed direct entry, then restores it before returning
to the gate. This is a decrement from depth two to one, not an unlock of the model.
The ordinary instruction/native/callback protocol can subsequently publish roots
and suspend the remaining lock during close.

Admission requires direct launch, no initializer depth, the reviewed outer entry,
exactly the expected depth two, runtime extra depth one, and no initializer mutex
owned by this thread. The caller chain, registry file scopes and saved exception
already have traced owners. Runtime extra depth becomes zero only for the body and
is restored together with the recursion level on normal and exceptional exit.
Additional host recursion is not normalized. Resource opt-out preserves the existing
path. No permission is extended to include/import initialization: it owns a different
gate and remains #738, together with the final host-entry audit/matrix for #718.

The fixture compiles an immutable single-file module, retains its borrowed image
until after process destruction, installs private test builtins into its scope and
executes it with `run_module_file`. 180 cases cover ten ownership/control-flow cases
across VM/native/mixed and reviewed callbacks, each with forced/manual/passive GC.
A real peer runs and collects during delayed close; results, exceptions, external
owners, active operations, silent close failure and independent pending packages
are preserved. Final execution/initializer depths, roots and memory balance are
checked. A separate host-recursion test enters with an extra model lock: the builtin
observes depth three and no admitted cleanup batch, recursive `run_module_file`
refuses without changing context/PC/roots, and the host's original depth is restored.

## Parked initializer gate (#740)

Initializer mutex acquisition used to imply that the preceding foreign initializer
had published its result. Temporarily unlocking it for cleanup would invalidate that
assumption. The model now has an explicit, process-local gate reservation represented
by a noncopyable `module_initializer_pause_t` owned by the active initializer's OS
thread. Parking requires its current included-file frame and the model lock, rejects
direct launch/GC/teardown/release cascades, records the complete initializer recursion,
and releases that physical mutex without changing file readiness or the initializer
stack. It does not publish roots or suspend the model lock.

Both foreign file observation and competing initialization use the same gate-acquire
loop. If the owner is parked, a contender drops the physical gate and waits on
`threads_changed` under the recursive model mutex. That wait releases/restores the
whole execution recursion. Existing waiter/GC-observer intervals cover both physical
mutex contention and reservation waits. `initializer_park_waiters` records the latter
subset for deterministic diagnostics; it is not an additional GC participant count.

Resume first releases the model lock, reacquires exactly the saved gate depth, then
restores execution recursion. This preserves lock ordering against contenders which
may hold the physical gate while waiting for the model. Only after reacquisition does
it clear the reservation and broadcast. The initializer still owns the gate and must
publish INITIALIZED/FAILED before other initializers/readers proceed. No borrowed
pointer to the stack token survives in a waiter. Tokens must remain alive until resume;
no model reentry or callbacks are allowed by the owner while parked. All managed C
references must already be protected before resume's model-lock suspension.

Four deterministic OS-thread tests cover observer/other-initializer × success/failure.
The contender proves the physical mutex is free, then reaches a counted reservation
wait before the owner can resume. It cannot observe an unfinished result or execute
a new initializer. The tests verify two levels of initializer recursion, execution
depth restoration, repeated-pause refusal, empty resume, publication, balanced waiter
counts and no leaks. Existing GC/module and direct-entry tests remain regression checks.
The initial #740 change only introduced the parking API. VM integration follows
in #743 below; the remaining #738 matrix is tracked by #741/#744. A worker depending
on the same unpublished initializer cannot be promised progress before publication.

## Cleanup inside reviewed initializers (#743)

VM cleanup now uses the parking protocol above. Admission requires equal logical
and GC-reviewed initialization depths, the same number of initializer mutex levels,
and exactly one execution-lock level plus those reviewed wrappers. Unknown host
recursion and blocked/unreviewed C frames remain excluded. The common file executor
serves both INCLUDE and IMPORT; the new acceptance fixtures exercise nested INCLUDE.
Explicit cross-image IMPORT acceptance and the final audit remain #744.

The module executor suspends the outer instruction's cleanup scope while driving
inner instructions. Native CALL drivers and explicit builtin callbacks inherit the
reviewed wrapper depth and preserve separate batches. After each full instruction,
cleanup publishes its participant, parks the entire initializer gate recursion,
releases all execution-lock levels, drains its batch, and restores both locks.
Publication remains active during gate reacquisition, which can itself release the
execution lock. Only after resume completes does cleanup withdraw its participant.
Logical initializer ownership, initialization counters and file publication do not
change during close. An unrelated worker can run and collect; a worker depending
on the same unfinished initializer still must wait for publication.

Tracing ownership at this boundary:

| Live value | Owner during the wait |
| --- | --- |
| Suspended caller and file scopes | Context chain and process module registry |
| Displaced module exception | `saved_root` until the module executor restores it |
| Operand prefix, result and current exception | Thread stack / exception slot |
| Pending return or throw in finally | Context `pending_value` |
| Selected constructor functions and receiver | Registered `init_snapshot` root |
| Native CALL callable, receiver and actual values | CALL roots and installed context/arguments |
| Callback C locals, displaced exception and returned values | Explicit callback root scopes |
| Detached cleanup obligations | Native-only batch; no model pointers |

The 234 `core.resource_initializer` tests use two nested initializer frames and an
independent Goat worker. They cover return, nested calls, retained/external owners,
explicit repeated close, caught/uncaught exceptions, finally, active operations,
method arguments/receiver, constructor snapshots, and pending return/throw across
finally. Each runs with VM/native/mixed outer calls, with/without explicit callbacks,
and forced/manual/passive GC. The peer proves physical gate availability, checks
both logical initializer counters, runs bytecode and collections, and drains its
own package before releasing close. Tests check silent close failure, publication
success/failure, restored callback depths, and balanced roots/native tasks/memory.

Snapshot fixtures replace a selected constructor during construction. The old
function must survive exclusively through snapshot ownership. Constructors in these
fixtures deliberately execute in the VM; native variants bind their enclosing
function. At the #743 step, native constructors/operators still lacked reviewed cleanup
admission. That gap is addressed by #746 below. Cross-image imports, nonempty
outer module packages and the remaining host paths continue in #747. #741/#718/#712 remain open; the resource owner remains test-only
and sweep/teardown remains #708.

## Native operators and constructors (#746)

Both VM call sites of `call_operator_handler` now use `call_vm_operator`:
`execute_selected_operator` and `advance_init_snapshot`. The bridge waits for the
function origin using the existing observed protocol, clears inherited call
permission, and grants a participant only to a dynamic Goat function (or the
already reviewed StringBuilder append builtin) at a proven VM executor boundary.
It restores the previous participant/depth on return. Merely invoking a builtin
as an operator does not opt it into blocking, callback, or cleanup protocols.
Raw model/host calls remain outside this VM bridge.

The selected function and receiver have an explicit GC root scope for the entire
model call, including native continuation execution and result-policy handling.
Actual arguments stay on the operand stack until `dynamic_call_impl` captures them
in the callee context's argument snapshot. Native CALL machinery then isolates the
outer package as before. Constructor snapshots retain all remaining functions and
the receiver; pending values and exceptions retain their existing context/thread
owners. No borrowed constructor-array pointer is reused after the call.

| Completion policy | Cleanup behavior |
| --- | --- |
| Value | Returned object remains owned by the operand stack |
| Boolean / negated boolean | Type validation and negation run after the call; errors retain their normal trace |
| Discard (constructor / setter) | The discarded result is released into the restored outer instruction package |
| Exception | Native boundary preserves the caller; ordinary VM unwinding resumes after the bridge |

Tests now bind the actual snapshot constructors to native drivers; mixed mode binds
only the final constructor. Another 564 positive cases cover standalone execution,
direct module entry and nested include, VM/native/mixed and callback-native calls,
and forced/manual/passive GC. They exercise constructor failure, discarded resource
return, external ownership, active operations, replaced snapshot functions, and
operator return/throw, retained/external ownership, active operations, explicit
close, boolean validation, negated fallback, unary and setter discard. Selected
operators remove their own property before waiting where that does not recurse
through the setter. Actual temporary arguments and receiver data survive peer GC.
Six negative builtin-operator cases retain the reentry/GC/callback exclusions and
their pending outer package. Both suites require silent close failure and balanced
native tasks, GC roots and memory.

This completes the native constructor/operator part of #744. Cross-image IMPORT,
nonempty outer module packages and the final host-path matrix remain #747.
The model resource remains test-only; sweep/teardown still belongs to #708.

### Recursive host entry without direct launch (#747)

`core.resource_module_entry.host-indirect` enters `run_module_file` with an
already-held execution lock and no prepared direct-launch identity. The module
therefore takes the initializer gate, but the extra host frame prevents GC-reviewed
initializer admission. The builtin observes execution depth 3, initializer depth 1,
logical initialization depth 1, reviewed depth 0, and no cleanup batch. A recursive
`run_module_file` is rejected without changing context, PC, exception or root count.
After completion, the host retains exactly its original lock level; the initializer
gate, GC session, execution state and roots are released and memory balances.
This is a negative admission test, not positive cross-image import acceptance;
that matrix and nonempty outer module batches remain required by #747.

## Cross-image import acceptance (#747)

`core.resource_import` compiles a consumer against a real packaged dependency,
resolves its exact import binding, and executes separate immutable images with
independent descriptor caches. Temporary packaging files are removed before VM
execution. The dependency initializes a three-file include chain. A reviewed
callback holds a nonempty native cleanup package across the import; its C-only
values and displaced exception remain rooted and its package is restored unchanged.

The first close waits for an independent Goat worker. That worker runs bytecode,
requests collections and drains its own resource, and waits until a second Goat
importer has entered the counted initializer wait before permitting close. The
second importer cannot observe partial initialization. Successful imports are
repeated without reexecution; failed imports return the identical exception object.
Thirty-nine cases cover return, nested calls, retained/external ownership, explicit
close, exception/finally/uncaught, active operations, method receivers, constructor
snapshots and pending return/throw, under forced/manual/passive GC. Close failures
remain silent; roots, tasks, lock depths and memory balance at process destruction.

| Boundary | Acceptance evidence |
| --- | --- |
| Ordinary VM / native CALL / startup | resource_boundary |
| Explicit synchronous C callback, nonempty outer package | resource_callback; resource_import |
| Direct module entry | resource_module_entry |
| Included initializer, nested native/callback calls | resource_initializer |
| Cross-image import and competing importer | resource_import |
| Native operator / constructor | resource_operator |
| Publication reservation and physical gate release | module_initializer_pause |
| Unreviewed builtin / recursive host | resource_reentry; resource_module_entry.host; host-indirect |

INCLUDE/IMPORT executors do not release an operand before entering the module:
their immediate instruction package is empty. The nonempty enclosing callback
package tests the actual outer obligation across both operators; it must not be
stolen by an inner instruction. Arbitrary host C frames remain excluded rather
than becoming implicit cleanup boundaries.

## Cycles, process shutdown and native wrappers

With resource cleanup enabled, a raw collection request during execution goes to
the active GC session. Once all participants have published their roots, the
collector reconciles references and sweeps the graph. Each dying resource owner
transfers its native reference to the current sweep batch. The collector finishes
its accounting and detaches the batch before dropping the execution lock and
parking any initializer gate. Participants stay published during the drain.
Another worker can run bytecode and collect new cycles into its own batch.

Normal process destruction starts after workers have joined and the GC session
has ended. Thread and registered roots, heap objects and module state are released
into a private teardown batch. Close callbacks finish before process mutexes and
conditions are destroyed.

A wrapper pins its lower native control when it is created. Its close callback
attempts a flush, then requests lower close even if the flush failed. The first
claimant owns the lower close task. Other wrappers and explicit callers share
its result. Each control retains its own callback status, and a surviving lower
Goat owner observes the closed state. Sweeping either model object first is safe
because the native records own their dependencies.

The `core.resource_lifecycle` tests cover both sweep orders, a rooted or
unreachable lower owner, shared wrappers, explicit and automatic close, and
independent flush and close failures. The worker tests force a second cycle
collection and close while the first sweep callback is waiting.

## CLI ownership between runs

The module runner (source and saved bytecode) and the REPL enable resource
cleanup when configuring their exclusively owned process. Between REPL commands
all workers from the previous run have joined. The CLI holds the execution lock
while restoring the session context, updating its root and dropping stack and
exception values. It detaches the resulting cleanup batch, unlocks, then drains
it before starting the next command. The registered session root survives until
process destruction, including when input ends immediately after an exception.
