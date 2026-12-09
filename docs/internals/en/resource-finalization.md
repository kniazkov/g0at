# External resource finalization: investigation #677

Status: architectural proposal for #679, not a stream implementation or approval
of a background service. Parent checklist: #672. Inspected baseline:
`d133e91c4c042fd419b1476a77bbe4bbc45aeae8`.

## Evidence in the current runtime

| Path | Current behavior | Consequence of blocking in its callback |
| --- | --- | --- |
| Last DECREF | `enqueue_last_ref_release` in `src/model/process.c` drains synchronously with `draining_releases` set | Execution lock remains held in normal VM execution; collection is refused |
| Normal return | Return/context destruction in `src/vm/vm.c`, `destroy_context` in `src/model/context.c` release owned values | Caller cannot resume until destruction finishes |
| Exception | VM unwinding also calls `destroy_context` | Same obstruction; automatic cleanup must preserve the original exception |
| Dead cycle | `collect_garbage` in `src/vm/gc.c` reconciles edges, then sweeps under `gc_collecting` | The traversal and the process execution lock cannot be abandoned mid-sweep |
| Normal process destruction | `destroy_process` requires no active GC session, destroys threads, roots, objects, then synchronization | Exclusive teardown, not a live GC participant; builtin wait publication cannot be used |

`array.c` demonstrates separate last-reference, sweep and unconditional release
callbacks. Sweep must not dereference already freed edge targets. Adding cleanup
only to `finalize_last_ref` would miss cycles and shutdown. The existing pending
release list is intrusive, synchronous and belongs to the object graph; it is not
an external-resource work queue.

`gc_call_wait_begin` requires a current builtin participant with precisely one
blocked scope and matching initialization/recursive-lock depth. It may return
NULL. `process_execution_suspend` alone does not publish roots. In particular,
`thread->context = destroy_context(thread->context)` still points at the old
context during the call. Publishing from there can expose freed access metadata
or an inconsistent graph. Never clear GC exclusion flags to force a collection.

## Controlled reproduction

`test/src/component/resource_finalization_testing.c` attaches test-only callbacks
to one real array's copied vtable, retaining the production reference counting,
context destruction, marking, reconciliation and sweep. The fake close waits on a
condition variable. An independent host thread waits for callback entry, probes
the execution mutex, and then permits close to finish. There are no sleep-based
assertions and no production hooks or actual streams.

The `decref`, `return`, `exception`, and `cycle` cases require the mutex probe to
report BUSY while close is parked. Thus another executor or collector requiring
that mutex cannot enter. Return/exception execute Goat bytecode and check that
close completed before continuation; the exception case checks the original
string. `shutdown` runs actual exclusive `destroy_process` without holding the
execution mutex: the probe succeeds, but destruction still awaits close and no
live GC session exists. All cases require exactly one close and allocator balance.
The destructor also checks its exclusion phase and absence of builtin wait
publication. A passing result documents the current obstruction, not a successful
implementation of concurrent finalization. This probe is not proof of progress
of another Goat worker, native execution, or real `fclose`.

Reproduce on Linux or Windows with the repository's C11 toolchain:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target resource_finalization_testing
ctest --test-dir build -R '^core.resource_finalization\.' --output-on-failure
```

CTest gives each case a 30-second failure timeout. The test uses the portable
`os_thread` mutex/condition API; Windows execution must be verified by CI, not
inferred from a Linux run. Real blocking-I/O progress tests already exist in
`gc_io_testing.c`; they concern published builtin calls, not destructors.

## Proposed ownership and two phases

1. Under the process execution lock, the destructor transfers the external
   handle, buffer storage, codec state needed for flushing and a close obligation
   into an independent native control record. The object becomes irrevocably
   closed and can be reclaimed. Enqueue must not allocate on the destruction
   path: reserve the record when acquiring the resource. Failure to create that
   record must prevent acquiring/publishing an unmanaged handle.
2. Finish the complete release cascade or sweep and restore all graph invariants.
   Keep a native completion batch owned by the initiating execution operation.
   It contains no borrowed Goat object, context, field cell or exception pointer.
3. At an audited stable execution boundary, root/publish all surviving values,
   including return values and pending exceptions; then drop the full execution
   lock depth. Perform blocking cleanup of that batch and wait for completion.
   Reacquire the execution lock, withdraw publication and only then resume the
   caller or transfer control to the exception handler.

This proposes a general destruction-completion barrier, not a scan for local
streams or compiler-inserted file closes. Other threads must not inherit or wait
for an unrelated batch. Reference-counted resources lost on ordinary return must
finish before caller continuation, including native-to-VM and VM-to-native
returns. A cyclic local object is not destroyed by DECREF; this proposal does not
promise detection of every unreachable cycle at every function return. Its close
obligation arises when GC detects the cycle. If #672 intends the stronger
cycle-at-return guarantee, it requires an explicit contract decision and extra
collection work; do not silently claim it here.

Native control records need their own lifetime/ownership, independent of GC.
Active I/O pins a record; a single transition from open to closing claims close
exactly once, including explicit close racing automatic cleanup. Later users see
closed state. An in-progress close cannot be mistaken for a reusable handle.
Retire the handle after the attempt even on failure; do not retry `fclose` on the
same pointer. Automatic failures are discarded without Goat allocation, output
or replacing a pending exception. Explicit close retains its error contract.

A wrapper record owns its pending bytes and a native reference to its lower
record. Its batch flushes outer data before closing lower resources, attempting
lower close even after flush failure. Multiple wrappers and a surviving lower
Goat object share the same close state. Sweep order must not determine close
order: dependencies must already exist in native records before sweep begins.
No queue entry may call back into a destroyed Goat wrapper. Direct lower close
wins through the shared state; stale wrapper data cannot reopen it.

## Lock and completion protocol

- Detach/graph mutation uses the execution lock only; never wait for I/O there.
- Publish stable roots and release execution protection before acquiring any
  potentially contended resource lock, waiting for close ownership, or doing I/O.
- Wrapper operations acquire locks outer-to-inner; no backend takes an outer lock.
  Close dependencies must be acyclic native ownership, independently of arbitrary
  cycles in the Goat graph. Shared lower resources serialize on their own lock.
- Release resource locks before reacquiring execution protection. Completion queue
  synchronization must never be held during backend calls or while waiting for
  the execution lock. Otherwise an ordinary operation can deadlock with cleanup.
- Existing module initialization locks/ownership, blocked builtin scopes and
  recursive host frames need a separate audit: publication cannot be asserted
  merely because the execution mutex was released. Defer to a suitable boundary
  without letting the dependent return/exception escape first. If no such boundary
  exists, #679 must split out the required protocol change.
- After sweep, clear `gc_collecting` through the normal completed-pass path before
  cleanup; publish the collector participant at a stable boundary. Other threads
  may then collect while the native batch is blocked. Do not let later collections
  attach unrelated work to an already waiting batch.
- Normal shutdown first quiesces/joins workers and ends the session, then detaches
  all remaining resources. Drain native dependency batches before destroying
  process-owned completion infrastructure. No GC publication is needed after
  exclusive teardown. Immediate `exit()`/fatal termination is a different path;
  this proposal does not change its existing termination guarantees.

A dedicated worker is **not required or approved** by this investigation. The
initiating OS thread could drain its batch outside the lock. A single global
worker could stall every unrelated close behind one blocked resource. Either
strategy needs the same ownership, roots, boundary and completion guarantees;
just enqueueing and returning violates synchronous last-reference cleanup.

Synchronous close cannot guarantee bounded return time. If close waits for an
external reader, unrelated Goat execution can progress after publication. If the
reader can only run after this very function returns, there is a semantic deadlock
that releasing the execution lock cannot fix. Preserve the synchronous contract
and document the conflict; do not invent cancellation/timeouts in this step.

## Required follow-up acceptance matrix (#679, #687, #694)

For last DECREF, normal/nested return, exception unwind, cycles and normal shutdown:
use a controllable backend with entry/release/completion signals. While parked,
a real second Goat worker must make observable progress and complete GC; then a
host controller releases close. Return/handler continuation must remain blocked
until its own batch finishes. Shutdown instead checks worker quiescence and drain
before infrastructure destruction. Cover bytecode, native continuations, startup
calls, nested builtin calls and initialization boundaries explicitly.

Check returned/externally retained streams remain open; wrapper loss closes a
retained lower stream; overlapping wrappers, explicit/automatic close races,
cycles and repeated close attempt each handle once. Inject flush failure, close
failure and both: still attempt lower close, preserve the original user exception,
produce no automatic stdout/stderr, reclaim all objects and records. Verify actual
descriptor release and successful buffered output separately from object flags.
Use ASan/UBSan and Windows CI; unsupported environments are not a passing result.

## System I/O references

[`fclose`](https://man7.org/linux/man-pages/man3/fclose.3.html) flushes and closes;
subsequent access to the stream is invalid regardless of return status.
[`pipe`](https://man7.org/linux/man-pages/man7/pipe.7.html) documents blocking writes
to a full pipe. A buffered close can therefore wait indefinitely, including on
redirected stdout. The controlled backend models that wait without relying on
pipe capacity or OS timing.

## Local validation of this PR

Linux Debug: all five cases passed. ASan/UBSan: all five passed with
`ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1`. LeakSanitizer could not
run in this host (fatal ptrace/environment error), so no LSan result is claimed.
The allocator-balance assertions passed. clang-format 18 passed. Documentation
example references passed; the Doxygen stage could not run because Doxygen is not
installed. Windows and full documentation validation remain CI checks. The five
cases are included in existing Linux/Windows Debug/Release and sanitizer jobs;
no additional CI jobs are introduced.

## Standard channel backends

The binary backend owns a non-inheritable duplicate of each selected host descriptor. Closing it releases the duplicate once and leaves the host’s standard stream available. Duplicates share the OS file position. Redirected streams transfer bytes directly, including CR, LF and Ctrl-Z on Windows. The standard input backend retains unread bytes from a short request. Its reported position and relative seeks account for those bytes, and a successful seek to another position discards them. An input read from a pipe can return as soon as data is available. The caller serializes access to each backend.
