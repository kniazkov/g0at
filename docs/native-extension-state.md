# Per-instance extension state lifecycle (#1279)

A checked extension image and its static C data may be shared by multiple
Goat processes. The state owner belongs instead to one explicit module
instance and extension group. Each instance has an independent state phase,
allocation, native initialization status and callback obligation. The common
image never holds references to another VM or its GC. Creation, import,
metadata probe and code mapping alone allocate no state and invoke no
extension initializer.

The caller obtains an ordinary code-use pin from the existing checked image
and enters the required platform scope. The state preparation operation is
explicit and runs outside the VM execution lock. Under the image mutex one
caller changes the instance from COLD to PREPARING. It drops that mutex
before allocating or running `init`. Other callers wait on a condition and
can observe only READY, the original cached failure, or stop. No spin or retry
of a failed initializer. The allocation is zeroed, with the requested power
of two alignment; the host retains the original allocation base separately.
Zero size/alignment means NULL, but an explicitly supplied init still runs.
An unrepresentable size or alignment/overflow fails before allocation or native
code with `GOAT_EXT_OUT_OF_MEMORY`. Actual host allocator exhaustion retains
the existing Goat fatal allocation/watchdog policy; no alternate raw allocator
bypasses memory accounting. A native init's nonzero status, including
`GOAT_EXT_OUT_OF_MEMORY`, is recoverable and retained unchanged. The host frees
its own failed block; init is responsible for its external resources, and
dispose is never called for an unsuccessful preparation.

Once READY, each successfully prepared ordinary pin may borrow the state,
including NULL for a zero-size state. The pin protects the allocation and
mapped code through the physical return; the owner of the state synchronizes
contents between concurrent users. The host does not make a state block a GC
root. The eventual VM entry path must also check the #1019 stop state before
invoking entry and before publishing a result. Stop itself is nonblocking:
it wakes pending waiters, rejects new calls, and does not asynchronously
cancel an initializer. If the initializer succeeds after stop, the result is
not returned as a new ordinary state use. The now-prepared allocation still
belongs to the stopped instance and requires disposal.

After stop and all ordinary pins drain, a one-shot disposal pin keeps the
image/lease live while the caller enters the platform scope and explicitly
disposes. The optional callback runs once outside locks, before host storage
is freed. Cold, failed and never-used instances have no callback obligation.
A final instance reference cannot be released while preparation or successful
state is outstanding unless a disposal pin retains that obligation. The
disposal pin cannot end before successful state disposal. If scope entry is
unavailable, the owner must keep its pin and retry on the permitted thread;
it must not silently abandon the callback or unload the library.

This is an internal lifecycle step, not a public Goat call frame or
`api->state(call)` implementation. Public module-instance binding follows
#1280, the actual borrowed call context and state accessor follow #1147,
and execution follows #1149. The SDK test hosts have private call structures
only to exercise actual callbacks.

Portable tests cover alignment, NULL state, init-only/dispose-only/no callback,
impossible extent, exact OOM cache, stop during initialization, failed and
late-successful initializer, pin drain, final reference refusal, cold cleanup
and independent images. Real SDK fixtures additionally exercise local counts
A/B/A = 1/1/2 and shared static = 1/2/3; two groups mapped within one delivery;
signal-ordered two-enter failure with no entry calls, and neighboring instances
remaining functional. Native Linux runs these actual callbacks; Windows
cross-build is supplemental and actual hosted Windows execution is mandatory.
