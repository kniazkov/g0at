# Native cleanup batches (#706)

First implementation step of coordinating issue #679, following the
[finalization investigation](resource-finalization.md). This library does not
connect resources to VM objects yet. #707 supplies ownership/control records,
last-reference completion barriers and GC publication; #708 supplies sweep,
normal shutdown, dependency ordering and the full acceptance matrix. These steps
remain prerequisites for the dependent stream work in #672.

## Ownership and execution

`lib/resources/resource_cleanup.h` depends only on native allocation. A task owns
its native payload and two callbacks: `close` attempts cleanup once and returns
an integer status; `dispose` releases state regardless of that status. Reserve
the task before acquiring the external handle. Invalid callbacks return NULL
without taking ownership; OOM follows the existing fatal ALLOC policy. A payload
should initially represent an unacquired handle, so the same cleanup path remains
valid if resource acquisition fails. Even that task must eventually be drained.

A sole owner holds `resource_cleanup_task_t *`. `enqueue_resource_cleanup` moves
it into a batch and clears the owner slot. Enqueueing an empty slot returns false;
there is no allocation, callback, wait or diagnostic. A copied pointer is not a
second owner: duplicate aliases and shallow copies of nonempty batches are
invalid. This primitive guarantees one attempt for correctly transferred tasks;
it does not implement shared stream close arbitration or atomic reference counts.
Those belong to the native resource control record in #707.

`take_resource_cleanup_batch` moves the entire FIFO into a returned value and
empties the original. It also performs no allocation or callbacks. The owner may
then disappear: the task and its buffers remain independent. Tasks must not retain
borrowed Goat objects, contexts or exceptions. Native test observers are permitted
only when their lifetime is separately guaranteed through drain completion.

`drain_resource_cleanup_batch` first detaches the current contents, then for each
task calls close, dispose and frees the task. A nonzero close result is discarded:
there is no retry, output, exception conversion or early exit. Dispose and later
tasks still run. Callbacks must return normally, without longjmp, throwing across
C frames or reentering the Goat model. They are responsible for remaining silent;
the utility adds no diagnostics and cannot suppress arbitrary callback output.

The drain covers only tasks present at entry. Later arrivals belong to the reused
empty batch and require a later drain. No recursive global drain, global lock or
background worker is introduced. A blocked batch cannot monopolize an unrelated
batch's executor. Within a batch execution is FIFO and may wait indefinitely;
there is no cancellation or bounded-close guarantee.

## Synchronization contract

The caller exclusively owns each mutable batch and owner slot, or serializes all
access with its own lock. Enqueue/detach are **not** lock-free concurrent queue
operations. A detached batch may be transferred to another OS thread using a
proper synchronized handoff. Concurrent mutation of different batches is safe;
concurrent enqueue against the same batch during its detachment is not supported.
After a synchronized handoff confirms detachment, the emptied source can be reused.

This utility cannot discover whether a caller holds execution or resource locks.
Future model integration must detach during destruction, finish graph mutation,
publish surviving roots, release execution protection, and only then drain its
own packet before the dependent return/exception continues. GC must finish its
unsafe traversal first; shutdown must drain before destroying infrastructure.
No callback may access an already reclaimed model owner. The native tests do not
prove any of these future VM guarantees. Close-vs-active-I/O coordination and
outer-wrapper-before-lower-resource ordering are also not provided by FIFO alone.

## Validation

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target resource_cleanup_testing
ctest --test-dir build -L '^resource-cleanup$' --output-on-failure
```

The ownership case frees the stand-in owner before drain and checks its native
buffer survives. It checks empty/repeated drains, invalid callbacks, slot clearing
and allocation balance during enqueue/detach. The error case verifies all close
and dispose calls in exact FIFO order after four failures, without retries. The
arrivals case enqueues from a callback onto the now-empty original batch: the new
task must survive until the next drain. The parallel case blocks one callback on
a condition variable; a second executor must finish a separate batch before it
can release the first. No sleep or timing threshold decides success. All cases
check allocator balance; the CMake harness captures stdout and stderr and requires
both to be empty, failing on any exit error or a 25-second watchdog timeout.
CTest's outer timeout is 30 seconds. The runner links only `goat_common`, not VM.
Existing Linux/Windows Debug/Release and ASan/UBSan CI jobs include these tests.
