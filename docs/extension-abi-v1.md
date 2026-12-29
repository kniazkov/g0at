# Public extension ABI v1

An extension is a separately built C11 DLL or SO. Include
[`<goat/extension.h>`](../include/goat/extension.h) and declare its descriptor in
exactly one C translation unit. The extension ABI is distinct from Goat's
native specialization ABI, archive format and module version. Only the public
SDK headers are needed to compile a library; do not link the VM.

```c
#include <goat/extension.h>

GOAT_EXTENSION_V1();
```

This exports the immutable data symbol `goat_extension_descriptor_v1` and asks
for no state allocation or callbacks. With `GOAT_EXTENSION_V1(.init = init)`,
the initializer receives `NULL` and returns a `uint32_t` status. To request a
block, use `GOAT_EXTENSION_V1(.state = GOAT_STATE(journal_state), .init = init,
.dispose = dispose)`. The SDK records the C type's actual size and alignment.
The entry and both callbacks use `GOAT_MODULE_CALL`. Regular exported entry
functions also use `GOAT_MODULE_EXPORT`; they return a status, not a VM value.

The VM owns the block. The descriptor does not allocate or run code. A host
will validate the descriptor and exports before initialization, then prepare a
block per extension instance in a module. Only `GOAT_EXT_OK` publishes that
instance. On failure, initialization cleans up any auxiliary resources it
acquired; the host frees its block without calling `dispose`. On successful
retirement the host calls the optional disposer once, after outstanding calls
drain, then frees the block. With no block, the callbacks receive `NULL`, and
`api->state(call)` returns `NULL`. Extension authors synchronize any subsequent
mutations shared by several threads. `call` is opaque and borrowed for the
current entry only; neither it nor internal VM pointers may be saved or shared.

## Mandatory v1 call services (#1306)

The host now implements the actual immutable revision 1 service table. The
first two slots return the number of supplied arguments (`uint32_t`) and the
borrowed instance state pointer, respectively. A valid zero-argument call
returns 0 from `argc`; a valid call without state returns `NULL` from `state`.
There is no separate status slot in this prefix: an invalid context also
returns 0 / `NULL`. A caller must not infer validity from either value alone.

The host owns the frame until it exits the entry on the same OS thread. The
SDK's opaque `call` is a nonzero, non-repeating process-local identity, not a
pointer to an object the extension can read. Only the exact current thread's
top frame is accepted, before reading any trusted frame data. A nested entry
suspends the outer services until it exits; then the outer context is restored.
Wrong-thread, absent, retired and out-of-order contexts cannot read data or
revive a frame, even when the host reuses its frame storage. The state is
borrowed, never retained or freed by these services; the owner must keep it
live for the frame's duration. The existing prohibition on saving or sharing
`call` remains.

On qualified Linux/Windows x86 and ARM targets the opaque pointer ABI
transports a `uintptr_t` identity losslessly (round-trip checked at entry).
Unsupported representations, oversized argument counts or exhausted identities
fail before frame activation. No identity is recycled. This is a lifetime
check, not a sandbox or a cryptographic authorization mechanism: native code
that supplies the identical active token cannot be distinguished from its
legitimate owner, and malicious C code in the OS process is not isolated by it.

For example, an internal host frame with 3 arguments and a live state block
reports `api->argc(call) == 3` and `api->state(call) == state`; after leaving,
the same opaque token reports 0 / `NULL`, including during later frames.
`core.extension_call` tests the real functions using the current and frozen
v1 layouts, nested/retired handles and signal-ordered cross-thread calls.
This is not yet a public `native()` operation: the default receiver and the
checked public gate are #1307, binding state ownership is #1280, managed values
and results are #1308, and actual native entry is #1149. No extension entry,
initializer or disposer is invoked by this step.

## Compatibility

A descriptor carries its byte size, ABI, minimum service revision and minimum
service prefix size. The host checks both the metadata and the stable
descriptor prefix before calling anything. When reading an optional member,
first check the structure's size with `GOAT_EXTENSION_FIELD_AVAILABLE`; then
read the member. For services also check the revision that introduced it and
the function pointer. Revision 1 defines `argc` and `state`. Future services
append at the end of the table, and newer headers must continue to support the
revision 1 prefix if the extension elects it. Never reuse status values or
change published types, offsets, calling conventions or ownership rules in
v1. An incompatible change requires a new ABI.

`GOAT_EXTENSION_MIN_API_REVISION` selects the lowest supported API revision
(required across all entry paths). The initial SDK supports only revision 1.
The minimum revision is not a service count. The declared byte size is the
extent of the required prefix, not necessarily the size of the host's whole
table. Both also need to agree with the platform variant's metadata when the
Goat loader is implemented.

## Verify the header contract

```sh
cmake -S test/extension_abi -B build/extension-abi -DGOAT_INCLUDE_DIR=/path/to/sdk/include
cmake --build build/extension-abi --parallel 2
ctest --test-dir build/extension-abi -V
```

The test prints `extension ABI v1: four independent images, stable revision 1 prefix`.
Three libraries are built against the current SDK (empty, initializer only,
and aligned state with callbacks); another uses a frozen revision 1 header.
The same old library runs against original and extended service tables in a
test host, and rejects a table that reports a short prefix. Linux and Windows
use their system dynamic loaders in the test. This is a header/ABI prototype
check, not a Goat load, a console startup or an old/new released-VM test:
production compatibility and lifecycle are separate checklist items. See the
[console coverage map](../examples/native/console/docs/extension-abi-v1.md).

See [the v2 build descriptor](module-format-v2/README.md) for the per-variant
`minApiRevision` and a single build setting shared by the SDK and `.gmod`.

The [signature/effect declarations](module-format-v2/README.md#extension-function-signatures-and-effects-1132) describe Goat values and the author’s complete effect contract, not C ABI parameters. The descriptor does not enforce behavior; all branches and dependent libraries must be declared.
