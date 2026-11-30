# ByteArray concurrency and byte snapshots (#678)

## Shared protection

All model storage access uses the owning process's recursive `execution_mutex`,
or exclusive host access before execution/after joining all clients. This is
already the VM's object-graph lock: adding an independent buffer mutex would not
protect the public `length` field, GC accounting, object lifetime or cloning.
There is no additional per-array lock. Independent operations are consistent;
a sequence such as reading `length` and then indexing is not a transaction.
Long copies serialize other model work in the same process; this is not lock-free
or parallel byte processing. Different processes cannot share managed objects.

`run`/`run_module_file` and `program_thread_entry` in `src/vm/vm.c` enter this lock.
`schedule_and_reap` releases it between completed execution steps. Builtin method
and native fallback dispatch use the same protected model. The scalar native ABI
does not expose a mutable ByteArray pointer (`src/model/function.c`). A host
calling model functions directly must use `process_execution_enter/leave` or
have exclusive access; model APIs do not silently add a lock around every field.

## Access audit

| Access | Implementation | Protection extent |
| --- | --- | --- |
| Construction/init/literals, indexed reads/writes | `src/model/byte_array.c` | Entire operation, including allocation and public length update |
| append, resize, clear, shrinkToFit | Same | Bounds, allocation replacement, bytes, length and growth accounting |
| slice, copyTo, fill, indexOf | Same | Range/default length and copy/search, both operands under the same process lock |
| Hex rendering and nested notation | `byte_array_snapshot`, `src/model/user_defined_object.c` | Complete independent string creation |
| Equality/inequality | `src/model/common_methods.c` | Both lengths and all compared bytes |
| Boolean conversion, clone/flat payload, release and GC size measurement | `src/model/user_defined_object.c` | Whole model operation or exclusive teardown; clone storage is independently owned |
| String.toUtf8/fromUtf8 | `src/model/string_proto.c` | Encode/create or complete decoding, including embedded NUL |
| Future write source snapshot | `snapshot_byte_array_range` | Locks internally around validation, default length and copying |

`append`, `copyTo`, `indexOf` and `String.fromUtf8` may first observe another
module's object through `gc_observe_object`. That observation may suspend.
Storage pointers and ranges are obtained **after** it returns. No byte operation
or range validation is split across an observation, user callback or wait.
`get_byte_array_storage` returns a borrowed internal view, never permission to
access storage without protection. Its documented lock/exclusive-access contract
also applies to direct accesses to `byte_array` in the owning object implementation.
The plain `lib/bytes/byte_buffer` utility requires exclusive access supplied by
its owner; it is also used for private buffers and has no VM locks of its own.

Two-array operations cannot invert locks: both arrays belong to one process and
one lock covers them. Self-append reacquires its data address after growth;
`byte_buffer_copy_range` uses `memmove` for overlapping ranges. No temporary borrowed
pointer survives reallocation. The new snapshot always owns separate bytes.

## Internal range snapshot contract

`snapshot_byte_array_range(source, offset, length, output)` is an internal C API,
not a Goat method. `length == NULL` means the remainder at the instant the mutex
is acquired. `offset == size` accepts only a zero-length range. Checks use
subtraction, so SIZE_MAX cannot wrap into an accepted range. False reports an
invalid receiver, range or output without modifying output. The output must be
an independent zero-initialized `byte_buffer_t`; a nonempty output or source
storage passed as output is rejected. OOM retains the fatal allocator policy.

The caller guarantees the process lifetime and a traced source root for the
whole call. INCREF alone is not a GC root. The helper does not perform module
observation, grant access or publish a GC participant. A model operation must
perform those checks before asking for the snapshot. A host may use it without
owning execution_mutex if it already established the lifetime/root guarantees.
Recursive entry preserves the caller's original lock depth.

On success only private native bytes escape the lock. They remain valid after
source resize, clear, reallocation, collection and process destruction. Release
them with `byte_buffer_destroy`. A future `write` must release its outer execution
lock through the existing GC waiting protocol before blocking output; returning
from the helper releases only the lock level it acquired. Memory-stream mutation
must likewise reacquire execution protection and update bytes, public length and
GC accounting together. Do not hold a stream mutex while reacquiring execution
protection if another path takes these locks in the opposite order. No stream
API or resource finalization is introduced by this step.

## Reproduction and coverage

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target byte_array_concurrency_testing byte_array_testing
ctest --test-dir build -R '^core.byte_array(_concurrency\.|$)' --output-on-failure
```

Four modes (`fill`, `resize`, `pair`, `self`) use three actual OS threads and a
condition-variable barrier every round. Two mutators compete with a reader for
1,000 rounds; there is no sleep-based success condition. The reader snapshots
outside model protection, inspects the owned copy without the mutex, and also
exercises string conversion, slicing, search, equality, clone/flat, truthiness
and real GC under model protection. The mutators check indexed operations and
public length. `fill` rejects torn 64 KiB fills; `resize` races empty/growing/shrunk
storage against explicit/default ranges and accepts only legal states or range
failure. `pair` exercises opposite-direction copy/append; `self` exercises
self-append through growth and overlapping copy. Existing byte-buffer tests
verify exact nonuniform overlap results; these concurrent tests check lifetime,
coherence and absence of deadlock. Static boundary tests cover empty end ranges,
SIZE_MAX, invalid receivers, output aliasing, preserved recursive depth and a
snapshot that outlives the process.

The fifth mode, `vm`, runs two Goat `spawn` workers doing opposite-direction and
self operations while the main worker checks independent slices, clones, flat,
UTF-8 and hex values. Forced GC boundaries exercise actual dispatch and rooting.
Host tests alone would not verify VM lock ownership. Each case has a 60-second
CTest failure timeout. Existing Linux/Windows Debug/Release and sanitizer CI jobs
run the five modes; no additional jobs are created.
