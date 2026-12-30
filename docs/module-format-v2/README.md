# Goat build descriptor v2 (#1131, #1132)

[Schema](gmod.schema.json) extends the **source** descriptor only. The reader
still uses the unchanged [v1 schema](../module-format-v1/gmod.schema.json) for
`formatVersion: 1`; v1 rejects `extensions`. Any unsupported version is an
error. Version 2 retains the v1 module name/version, source, information,
`dependencies`, `resources` and `native` fields. `.gbin`, `module.json`,
bytecode and specialization ABI versions have not changed in this step.

```json
{
  "formatVersion": 2,
  "name": "console",
  "version": "1.0",
  "main": "console.goat",
  "resources": "assets",
  "dependencies": {"journal": "1.0"},
  "native": {"mode": "off"},
  "extensions": {
    "gui": {
      "abi": "goat.extension.v1",
      "functions": {"create": "goat_console_create_v1"},
      "variants": {
        "windows-x86_64-mingw64": {
          "library": "bin/win/goat_console.dll",
          "bundledLibraries": [],
          "minApiRevision": 1
        },
        "linux-x86_64-gnu": {
          "library": "bin/linux/libgoat_console.so",
          "bundledLibraries": ["bin/linux/libSDL3.so.0"],
          "minApiRevision": 2
        }
      }
    }
  }
}
```

- A group name is a portable module-style identifier. `functions` maps local
  keys to exact C symbol names (ASCII C identifiers). Keys are case sensitive
  and unique across the entire module, not just a group. ABI names, structure
  and unknown fields are checked before any file discovery. Both shorthand
  symbols and the optional signature/effect declarations below are accepted.
- `variants` uses the seven concrete base target identifiers established in
  [v1](../module-format-v1/README.md#targets-and-native-guards),
  with its implemented `+avx2` (x86-64) or `+sha2` (AArch64) suffixes.
  `host`, unknown profile names and incompatible suffixes are not portable
  variant identifiers. Profile validation does not probe the current host,
  OS versions, binaries or toolchain. Detailed requirements/selection and
  integrity still belong to #1133–#1136.
- Each variant requires `library` and `bundledLibraries`. Empty `[]` denotes
  no bundled dependencies. Paths are portable relative slash-separated paths
  from the `.gmod` directory; absolute paths, parent traversal, NUL, Windows
  reserved components, links/reparse points and directories are rejected.
  Every listed file, including other platforms' libraries, must exist as a
  regular file. At this step the source graph owns the resolved path and
  borrows declared group/profile/name from its owned descriptor; no binary
  bytes are read, loaded or executed. The file count is bounded by source
  graph limits. `native` still controls specializations, `dependencies` Goat
  modules, and `resources` ordinary assets; none is merged with extensions.
- `minApiRevision` is the positive uint32 requirement per variant; omitted
  means 1. SDK compile-time macros and the descriptor should come from a
  single build setting, as in the [journal descriptor prototype](../../examples/native/console/journal/CMakeLists.txt).
  The present SDK supports revision 1; the metadata reader can represent newer
  requirements without loading them. ABI version, API revision and format
  version differ. Authors include all mandatory paths, including cleanup and
  errors, when choosing their minimum revision.

A valid descriptor with nonempty `extensions` can be packed (#1245).
`goat build` validates its paths and packages only declared files without
execution. Since #1137, `goat run` can execute its ordinary Goat code and
read resources after verifying the complete graph. Local extension function
values can be bound (#1291); invocation is not implemented yet. No declaration is discarded
and no extension is loaded.
An explicitly missing library produces an earlier path error. Ordinary v1 and
extension-free v2 modules still build. No command is taken from the descriptor.

## Extension function signatures and effects (#1132)

The descriptor is the common declaration for all platform variants. The
following map mixes the shorthand (unknown contract), effects without a
signature, and a complete signature:

```json
{
  "line": {"symbol": "goat_journal_line_v1", "effects": ["callback"]},
  "write": {"symbol": "goat_journal_write_v1", "effects": ["writeState", "output"]},
  "count": {
    "symbol": "goat_journal_count_v1",
    "arguments": [],
    "returns": "Integer",
    "effects": ["readState"]
  },
  "create": "goat_console_create_v1"
}
```

Every object record requires the exact C export `symbol`. The optional
`arguments` and `returns` must occur together; `arguments: []` means zero
explicit Goat arguments, not an unknown signature. Argument order matters.
The finite case-sensitive vocabulary of this descriptor revision is the
built-in prototype names: Array, Boolean, ByteArray, ByteStream, Character,
Closeable, Function, Integer, Null, Number, Object, Real, Stream, String,
StringBuilder, StringStream. Unknown names, union/nullable expressions and
non-string types are rejected rather than silently interpreted. The C ABI's
`api`, `call`, and returned status code are not Goat argument/result types.
The contract describes only the normal Goat result, not exceptional exits.

Effects are independent of signatures:

| Declaration | Meaning |
| --- | --- |
| absent (including string shorthand) | Unknown, conservative: any effect is possible |
| `[]` | Explicitly no body effects or hidden mutable-state dependence |
| `["readState"]` | May read state changed by another call/thread or callback |
| `["writeState"]` | May change state, including read-modify-write |
| `["output"]` | Observable output and its ordering |
| `["callback"]` | May enter Goat; an unknown callback can have any effects |

Multiple effects can be combined; these names are case-sensitive and duplicate
or unknown entries are invalid. Reading and canonical writing preserve array
order and, separately, omission versus explicit emptiness. Authors are
responsible for complete declarations across **all branches**, including
actions before errors, exceptions and cancellation, calls into third-party
libraries, and every platform variant. Misdeclaring `count` as `effects: []`
could allow a future optimizer to reuse an old count after a write. Unknown
effects must be left unspecified, not claimed absent. A valid declaration
does not guarantee initialization succeeds, that a call cannot throw, that
arguments have no effects, or that an extension will complete. It grants no
thread-safety, lifetime or ownership privileges and does not permit retaining
the borrowed call frame. The descriptor reader neither loads code nor checks
the author's behavioral claims.

The common descriptor view borrows strings and arrays from its immutable
normalized JSON document; the owner frees that document, and consumers must
not retain pointers beyond its lifetime. The emitted schema and reader reject
incomplete pairs, invalid fields and unknown effects before inspecting any
library. Packaging into `module.json` and `mainHash` is #1133, run-time boundary
checks #1148, abstract return types #1152, and effect-based analysis #1160.
No such runtime functionality is implemented here.

## Copyable descriptor prototype

```sh
cmake -S examples/native/console/journal -B build/journal -DGOAT_INCLUDE_DIR="$PWD/include" -DGOAT_EXTENSION_PROFILE=linux-x86_64-gnu
cmake --build build/journal
```

The single cache variable `GOAT_EXTENSION_MIN_API_REVISION` populates both the
C descriptor macro and `build/journal/journal.gmod`. The output library path
matches the generated descriptor. On Windows use the matching MinGW profile,
not a host alias. The Goat bindings and C entries are prototypes; the entries intentionally
return `GOAT_EXT_EXTERNAL_ERROR`. The generated descriptor contains the
planned line/write/count contracts. The future `count(); write("Hello"); count()`
example (0, then output, then 1) is not executable yet. The current acceptance is descriptor validation and archive packing, not a
journal window or successful Goat call.

Verification: `core.json`, `integration.module_sources`, `integration.module_cli.basic`,
`format.schema.*`. Linux checks exercise source graph inventory, ready paths,
missing files and packing-only execution refusal. Windows packaging is verified only by
hosted CI; no runtime loading/ABI compatibility is claimed here.

[Русская версия](README.ru.md).

## Archive metadata and common identity (#1244)

[Module metadata schema v2](module.schema.json) is distinct from the build
descriptor. The JSON API reads and writes declarations. #1245 adds the packing-stage
container checks and CLI packaging; the direct from-parts constructor still
rejects extension archives since it cannot supply their payloads.
Ordinary extension-free builds still emit byte-for-byte compatible v1
metadata/identity. No ABI or bytecode-version bump and no synthetic FUNC.

A platform variant in `extensions.journal.variants` has the exact profile key
used in the descriptor. For example:

```json
{
  "abi": "goat.extension.v1",
  "functions": {
    "count": {"symbol": "goat_journal_count_v1", "arguments": [],
              "returns": "Integer", "effects": ["readState"]}
  },
  "variants": {
    "linux-x86_64-gnu+avx2": {
      "minApiRevision": 1,
      "target": {"os": "linux", "architecture": "x86_64", "bits": 64,
                 "endian": "little",
                 "cpuFeatures": ["sse2", "sse3", "ssse3", "sse4_1", "sse4_2", "avx", "avx2"],
                 "runtime": {"family": "glibc"}},
      "library": {"name": "extensions/journal/linux-x86_64-gnu+avx2/libjournal.so",
                  "hash": "1111111111111111111111111111111111111111111111111111111111111111"},
      "bundledLibraries": []
    }
  }
}
```

This example uses an illustrative digest, not a packaged library. Requirements
use v1 target terminology: absent `minimumOs` or `runtime.minimumVersion`
means genuinely unknown, never [0] or the builder's host version. Known
explicit numeric version tuples are normalized just as in v1. The profile
determines its CPU baseline and suffix, OS, architecture, bitness, endian and
runtime family. The portable helper establishes Windows 10 as the existing
Windows alias floor; no Linux kernel or runtime minimum is guessed. MinGW
MSVCRT and UCRT stay distinct. Unknown required versions produce no match in the metadata-only selector (#1136).

Each archive file record pairs the exact load name (including a Linux
SONAME suffix, e.g. `libSDL3.so.0`) with SHA-256. Names are confined to the
group/profile directory; duplicate or ASCII-case-colliding basenames among
the same variant's libraries are rejected, including the primary library.
Directories, source paths and malformed hashes are not accepted. The metadata alone does not verify the file bytes; #1245 checks each ZIP payload.

The common main-hash projection keeps `extensions`, with group names, ABI
and every function declaration including signature and effects, but removes
each group's entire `variants` member. The existing length-framed SHA-256
over canonical UTF-8 JSON and bytecode is unchanged. A different profile set,
file hash, CPU or API requirement therefore does not affect mainHash;
a changed common declaration or resource does. Shorthand and explicit
records, absent and empty arrays and ordered arguments/effects are preserved.
Canonical output sorts object keys and only order-independent lists
(target features and bundled library names).

`core.json` checks all profiles, exact fixed digest oracles independently
computed via Python hashlib, round-trip and malformed metadata, plus rejection of missing payloads and the direct-parts entry point. `format.schema.*` checks the generated schemas
without rewriting them. Actual archive files are checked by #1245, with loader and retention work deferred.

## Deterministic packing-only archives (#1245)

After building the journal SDK stub as above:

```sh
goat build build/journal/journal.gmod --module-dir ./modules --native off
goat run modules/journal/1.0.gbin --native off
```

The first command publishes a v2 archive containing `module.json`,
`bytecode.bin`, every declared ordinary resource and every explicitly listed
extension library under `extensions/<group>/<profile>/<load-name>`. The second
command runs ordinary Goat code, including resource access, after whole-graph
verification (#1137); it cannot call an extension function yet.
The writer and graph checker never run an initializer or load a DLL/SO.
`goat-merge` combines matching common declarations and retains each distinct extension profile (#1135).

The basename is preserved exactly, including DLL spelling and versioned SO
load names. Each listed file is opened beneath the descriptor directory
through the link-safe bounded reader; directory scans and source paths are
not part of packaging. No extension compiler, probe, cross-target execution
or library loading occurs. A file is limited to 64 MiB; resource and extension
snapshots together are limited to 256 MiB. Portable components, ZIP32 counts
and lengths, exact manifest mapping, duplicate/ASCII-fold colliding load
names and missing files are checked. One owned snapshot supplies both SHA-256
and ZIP bytes; the path is never reopened to hash or write. Failures preserve a
pre-existing destination. Native specializations, when requested, retain their
existing names and are compiled after the complete common identity is known.

Both existing validation passes check the exact extension record names and
stream CRC/SHA-256 for all declared payloads. The verified compressed snapshot now retains all extension payloads (#1134),
without extracting or loading them. Hash reporting uses the native-payload
check with the exact member path. Runtime acceptance remains later work
(#1136, #1137, #1138). There is no new
thread or ownership contract in the extension ABI here. The native-shared
library variant hashes remain separate from the common mainHash.

`integration.module_cli.extensions` builds a real host SDK stub with a load
sentinel, checks bytes and digests with an independent ZIP reader, includes a
synthetic foreign-profile payload (packaging only), checks identical archives
from separate roots and different variant ordering, native coexistence,
variant-only changes versus shared effects, missing/colliding/invalid files,
CRC-correct tampering and no initializer execution. On Linux the test also
checks symlink and a sparse oversized file. Windows packaging is exercised by
hosted CI; no Windows runtime load or cross execution is claimed.

## Verified immutable extension snapshots (#1134)

The container reads every declared library and bundled dependency, including
variants unavailable on the current host. ZIP layout/type/name uniqueness,
exact manifest correspondence, CRC and SHA-256 are checked before any
successful container is exposed. A valid foreign-only archive can be verified
without making it executable. An absent, extra, case-colliding, malformed or
CRC-correct but SHA-invalid member is an archive error. The existing
native-payload diagnostic records the precise extension member; a dedicated
extension inspection now shows the declaration and all profile records (#1135).

On successful validation a single owned compressed archive snapshot backs
ordinary resources **and** extension files (also when there are no ordinary
resources). The container's C API exposes count, exact full-name
`goat_module_container_extension_info` and
`goat_module_container_extension_visit` with bounded chunks. Names are
case-sensitive, including the group and profile; a different spelling or
resource namespace cannot resolve to an extension. The payload index uses
folded order for efficient lookup but verifies exact spelling. An immutable
container is kept alive by its owner; independent visits can be concurrent
with separate callback state. Callbacks borrow bytes only during each call.
There is no filesystem access, extraction, OS loader or executable address.
The caller's original ZIP buffer is not retained; replacing the archive file
after validation cannot change the bytes later visited.

The graph validator checks every reachable archive before any executable
snapshot. Since #1137, a verified extension-containing graph can execute
ordinary Goat code. Neither verification nor runtime scope construction
selects, extracts or loads extensions. Extension invocations are still not
implemented; no new native lifecycle or cancellation behavior is claimed.

Regression `integration.module_container` creates extension-only and
resource-coexisting ZIPs independently, tests missing/extra/duplicate/case/path
and CRC/SHA errors including a large foreign transitive library changed in its
last byte with CRC recomputed, and overwrites/frees the original buffer and
replaces the archive before repeated bounded visits. The independent
canonical identity digests for both metadata projections come from the
existing empty bytecode vector and framed SHA-256, without changing v1
vectors. `integration.module_cli.extensions` uses the real SDK stub and
checks that a corrupted unused foreign-profile payload in a reachable
dependency is reported before any consumer or initializer output; a load
sentinel remains absent. Linux local tests verify this behavior; Windows
hosted CI is required for its runtime-independent acceptance.

## Merging and inspecting extension profiles (#1135)

Build the same `journal` declaration separately for Windows x86-64, Linux
x86-64 and Linux AArch64. Provide each profile's actual files on its build
machine (the regression uses one real SDK stub and synthetic foreign files).
Then use the existing nonexecuting tools:

```sh
goat-merge journal.gbin journal-windows.gbin journal-linux.gbin journal-arm.gbin
goat-inspect journal.gbin
goat-inspect --json journal.gbin
```

Expected: one `journal.functions` table, three `variants` records with their
own target and `minApiRevision`, original library and bundled file names and
SHA-256 digests. Equal repeat profiles collapse; a different complete bundle
or minimum for the same group/profile fails, preserving any destination.
Input order does not affect canonical output. Different signatures, effects,
ABI, or ordinary resources change `mainHash` and reject the merge even when
bytecode is identical. An existing consumer pinned to the common `mainHash`
can inspect the enriched archive without rebuilding. All input files and the
published result are checked by the shared validator; expanded bytes are
owned temporarily by the synchronous merger and released on every exit.
Neither tool selects or loads an extension, extracts it, starts a Goat thread
or invokes an initializer. The merge and inspection operations never execute modules.

`integration.module_cli.extensions` checks the six input permutations, a
repeated profile, exact archive digests and resource/specialization coexistence,
common-declaration/bundle conflicts, an existing dependency pin and both
inspection formats. Linux runs this against a real host SDK stub; Windows
coverage is the same hosted integration scenario, not foreign DLL execution.

## Metadata-only extension selection (#1136)

`goat_module_extension_select` in `src/module/module_extension.h` accepts an
already verified immutable archive, an exact group name, measured host facts,
and the VM's supported **extension** ABI/revision pairs. It reuses the existing
platform compatibility rules for OS, architecture, process bitness, endian,
CPU baseline and prerequisites, runtime family, and version floors. It never
queries or modifies the archive payloads. The API is synchronous, borrows the
container and host facts, and returns borrowed profile/variant pointers only
on unique selection. No allocation, extraction, loader, initialization or
Goat execution occurs. Separate concurrent callers may use the same immutable
container with separate result and callback state.

For two otherwise compatible bundles of `goat.extension.v1`, the matrix in
#1010 §107.2 is:

| Minimum required | VM revision 1 | VM revision 2 |
| --- | --- | --- |
| 1 | selected | selected |
| 2 | no match (requires 2, available 1) | selected |

The tested revision 2 host is synthetic; the actual shipped SDK header
currently declares revision 1. Producer SDK version is not a selection input.
An unknown ABI is unavailable. Missing host facts for an explicit minimum
are distinct from missing minimum requirements. An explicit runtime `[0]`
means no additional runtime version floor, as in v1; **absence is unknown**,
and remains incompatible even if the host reports a high version. In particular
Windows aliases currently carry known OS 10 but no runtime minimum, and Linux
aliases carry neither minimum. Ordinary packaged archives using these defaults
are verified but not selectable until explicit required minima can be supplied
by the descriptor/packer; this task changes no schema and invents no values.

Two compatible profiles in one group (for example baseline x86-64 and AVX2
on a sufficiently capable host) are ambiguous, never ranked. A different
extension group remains independent. The optional synchronous callback gives
every candidate's platform reason mask, missing CPU prerequisite bits, required
ABI and API revision, available revision (zero if ABI absent), and match verdict.
No match, ambiguity, unknown group and invalid arguments are distinct statuses;
non-success returns no variant pointer. A later caller can retain scalar
failure details for call diagnostics without touching the OS loader.

`core.extension_selection` constructs an independently hashed v2 ZIP with a
real SDK stub bearing a load sentinel and explicit synthetic platform facts.
It tests all four API revision combinations, native target mismatches, unknown
required and host versions, AVX2 prerequisites, independent groups and ambiguity.
The linker-instrumented visitor must see zero calls; the SDK load sentinel
must remain absent. The same test runs on Linux and Windows hosted CI (foreign
payloads are never executed). Linux local checks exercise the host detector
only for actual facts, not to fill missing requirement minima. The independent VM policy is implemented in #1137 and local `native(name)`
binding in #1291. Availability and runtime invocation remain separate; this
selector by itself makes no promise of extension callability.

## Independent VM extension policy (#1137)

`--extensions on|off` defaults to `on` and is independent of the Goat native
optimizer. These options operate on exactly the same verified archive:

| Command flags | Native optimization | Extensions policy |
| --- | --- | --- |
| none | normal rules | allowed |
| `--native off` | disabled | allowed |
| `--extensions off` | normal rules | denied |
| both off | disabled | denied |

An explicit `on` is equivalent to omission. Unknown/missing values fail;
after `--` the token is a program argument. Example with a verified module
whose ordinary main prints `3` and reads a resource containing `resource`:

```sh
goat run modules/journal/1.gbin --native off --extensions off
# 3
# resource
```

The host sets the policy before execution, all reachable modules use the VM's
same value and cold child construction inherits the prohibition, including
standalone, module-graph and file entries. Attaching a graph or admitting a
child does not reset it. There is no Goat or internal enabling setter; the
host may only restrict a new VM before execution. The policy is a value, not
a reference into the parent. Extension archive verification, pure imports
and resource access are unchanged; invalid unused foreign profiles still
fail before initialization. The denied bundle receiver does not touch files,
call its extraction callback or load code even if another allowed VM has
already acquired a bundle.

This step does not wire extension calls to the loader. Local `native(name)`
binding is implemented in #1291; the metadata-only availability guard and
explicit test receiver are implemented in #1292. No extension code runs yet. This is not a sandbox for untrusted Goat or native code.

Tests: `core.unit`, `core.extension_bundle`, `integration.module_cli.basic`
and `integration.module_cli.extensions`; the latter uses a real SDK library
with a constructor marker, unchanged archives across the policy table,
a transitive import/resource and CRC-correct corrupt variants. Linux is
tested locally; Windows execution is verified by the platform CI.

## Module-bound extension function values (#1291)

`native(name)` accepts exactly one String that names a local key in the
verified metadata of the executing lexical module. For example, the journal
entry file can publish or rename an extension:

```goat
external count = native("count");
external readCount = count;
println(count.instanceOf(Function)); // true
println(callable(count)); // false: no real receiver
try { count(); } catch(e) { println(e); }
// Extension journal@1.0 journal/count: no compatible extension platform
```

The function owns its VM-local declaring identity, with a borrowed immutable
binding to the exact verified container, group, key and declared export.
Aliases, arguments, return values, reexports, `clone()`, and copied/flattened
ordinary object properties keep that identity; two modules may declare the same
key without sharing a binding. There is no path or symbol lookup. A literal
key such as `"path/name.ext"` is allowed if explicitly declared; an undeclared
path or raw export is rejected just like any missing or foreign key. No host
capabilities are queried during binding. A declared key can be bound even with
no matching variant, denied extension policy or missing receiver. Wrong
arity/type raises `INVALID_ARGUMENT`; an unknown key (including standalone
execution) raises the catchable diagnostic `Unknown local extension key`.
The pending call diagnostic is distinct. Normal callable objects and Goat
functions are unchanged, including operator dispatch; a user object's
unavailable extension `"()"` is not callable.

The managed extension function has its own kind and GC/refcount state, not a
Goat bytecode body, specialization descriptor or lexical capture. The immutable
metadata is held by the VM graph until all its objects are destroyed. No
parent-independent proof can be set for this kind; a direct Process.create
entry or nested cross-VM argument is rejected, while ordinary proven Goat
functions retain their behavior. A last reference and cycle collection reclaim
the object; neither initializes a native library. These rules do not establish
cross-VM extension transfer or actual native invocation.

`core.unit` verifies exact container/file/group/symbol, same-VM copied bindings,
forged proof refusal, cold argument rejection and last-reference/cyclic GC.
`integration.module_cli.extensions` imports two modules with the same key
but different verified variants, reexports, calls pending bindings and checks
a real SDK constructor marker stays absent with both policies. Linux is
tested locally; actual Windows execution requires hosted CI. Metadata
availability and injected test receiver follow in #1292; actual loader
integration is #1276, not this step.

## Deferred extraction and bundle leases (#1141)

The internal `module_extension_bundle.h` API is a shared preparation layer,
not an extension loader. Create an owner for one verified module/group and
its actual host/ABI facts; the metadata selector must find exactly one profile.
Creation only allocates the owner. A denied request does not touch files, even
if a bundle already exists. Import, `callable` and `goat-inspect` are not callers
of this extraction API. Runtime call binding remains later work; its caller
must explicitly authorize extraction using the VM policy from #1137.

An allowed first acquisition creates a fresh random owned directory in a
trusted existing parent and captures its filesystem identity. The selected
primary library and every declared bundled library are streamed from the
verified immutable snapshot; the original `.gbin` is never reopened. Only the
exact load-name basename is used, after portable archive path validation.
Exclusive single-file creation is anchored to the opened matching directory
(`openat` on Linux, `NtCreateFile` RootDirectory on Windows), refuses an existing
file/link, and never falls back to a reconstructed pathname. Unselected profiles
and unrelated resources are not extracted. Each output is closed and the root
identity checked before any complete bundle path is returned. A replaced root
is not recursively removed; cleanup also checks identity on the anchored handle.
The caller supplies a stable, trusted parent hierarchy and must prevent arbitrary
same-user modifications for the lifetime of the leased paths. This is not an
OS filesystem sandbox or a claim of DLL/SO loader isolation; those stages follow.

A per-owner mutex serializes concurrent first acquisitions. Overlapping leases
share one complete directory; distinct module/group owners never share a
bundle, even if names and hashes coincide. Keep a lease until all future OS
loader/receiver use finishes. Last release removes its owned directory; a later
acquisition may create a new one. The container must remain alive until owner
destruction succeeds. Destruction with active leases reports busy. No concurrent
destruction is permitted. Cancellation is cooperative before creation/files and
chunks; the callback must not reenter the same owner, and a ZIP visitor may
finish decompressing remaining chunks without writing. On cancellation or any
filesystem/snapshot failure, no lease escapes and partial output is removed.
If cleanup fails, the original cause and a separate owned cleanup diagnostic
are retained; the next authorized acquisition or destroy retries the owned
cleanup, never deleting a substituted directory. A failed destroy keeps the
owner for retry. Only after failed cleanup and without leases, the caller may
explicitly abandon the obligation: the residual pathname is transferred as
diagnostic evidence, not authority to delete a possible replacement. This
operation performs no filesystem deletion. Errors and paths are explicitly
owned and cleared by the caller.

`core.extension_bundle` uses the real journal SDK stub solely as data, two
independently hashed modules with same library names and different dependency
markers, and two profile records. A test receiver sees exactly three selected
files (journal, badge, ink) after the source archive has been overwritten.
It checks Unicode/space load names and directory paths, denial with empty and
live cache, second-file cancellation and an exclusive-create collision,
substitution before second creation and before last-owner deletion,
traversal/overwrite refusal, repeated lease and two concurrent requests ordered
by condition signals. Timeout is only a deadlock detector; the SDK load marker
must remain absent. Linux local tests exercise real filesystem operations;
Windows follows the same hosted scenario. No actual OS library loading or
VM function lifetime is asserted by this test.

## Delivery-owned extension images and VM-local pins (#1142)

The internal `module_extension_image.h` layer owns a selected bundle from
#1141 and a receiver-supplied opaque image handle. It is **not** the platform
loader: #1143/#1144 implement isolation, #1145 verifies the actual descriptor,
#1146 creates and disposes extension state, and #1137/#1138 bind runtime policy
and calls. The receiver in this regression only reads files and allocates a
fake handle. Neither Goat bytecode nor DLL/SO code executes here.

A delivery/group owner is explicit, never a global lookup by name or hash.
The host that shares one verified immutable graph may share its corresponding
extension image owner between VMs, retaining the graph/container until owner
teardown. The immutable graph itself contains no mutable image state or managed
VM pointers. Different deliveries get independent owners even if all bytes,
names and hashes match. Each VM/module instance has an independent handle;
repeat import retains the same instance, while creating a child VM's instance
never transfers any parent GC references. This layer allocates no SDK state and
retains no VM pointer; later #1146 supplies independent state and init/dispose.

Creation and repeat import do not open anything. A denied call cannot start
extraction or an open attempt. The first allowed entry claims the single
`OPENING` phase; extraction and the receiver's potentially blocking open run
outside the image lock. Other first entries wait on a condition. `READY`
publishes a unique image and one retained bundle lease; `FAILED` caches the
original cause and independently copies diagnostic text for later callers.
A stopped waiter is woken without cancelling another VM's open. If the opener
stops while foreign code is still running, the attempt may complete and publish
its shared image, but that instance receives `STOPPED`, not a call-use token.
No late result is admitted by a stopped instance. The host must use the real
#1019 foreign-activation pin and suspend its VM execution lock around blocking
entry/unwind; it must still check process stop under the execution lock before
publishing a result. This internal API does not mark a VM complete or claim
physical cancellation of arbitrary native code.

The image, VM-local instance and individual code-use pin have separate
lifetimes. An ordinary call pins its instance and image until the actual return,
including a late return after stop. The later state layer retains the instance
until its successfully prepared state has been finalized; it can acquire one
cleanup/dispose code pin only after stopping and draining ordinary uses. That
pin also keeps image and instance alive even after the last explicit VM instance
reference is dropped. It does not execute a destructor automatically or claim
state was initialized. Releasing an instance or stopping it never unloads code
used by another VM. The explicit delivery-owner teardown returns busy while any
instance/pin remains; callers serialize final owner destruction, and unload
occurs only before releasing the bundle lease, never the opposite order.

The receiver may report rejection after acquiring a handle; it still transfers
the handle for checked unload. A successful close consumes it; a failed close
must retain it and permit explicit retry, so the owner keeps the lease and will
not erase files of possibly live code. Failed open is cached with no automatic
retry, even when the rejected handle is later unloaded. On final explicit retry,
no successful unload is repeated. A cleanup failure after unload keeps the
bundle obligation; retry checks owned directory identity, or after failed
cleanup the trusted caller may explicitly take the residual diagnostic path
without deletion, never abandoning a live image. Returned error text/paths are
owned, while a use's image handle is borrowed only for that token's lifetime.

`core.extension_image_lifetime` uses the verified journal SDK bytes as data,
not as an executable library. The fake per-image atomic counter gives A/B/A
values **1, 2, 3**, the stand's independently managed VM-local counters give
**1, 1, 2**, and another delivery starts at 1. The stand orders first-open
waiters by condition signals, stops a waiter while the opener is still blocked,
then stops the opener and allows its late return while a peer receives the
ready image. It exercises repeated import, stopping a VM during an active use,
release while a fake destructor pin is live, one checked unload, rejection
before/after handle acquisition, retained handle on failed unload and retry
versus explicit cleanup abandonment. It also verifies exact recovered bundle
bytes and absence of the real SDK constructor marker. Linux runs the actual
filesystem and OS-thread primitives; Windows runs the same hosted test. This is
an image-owner/receiver stand, not real SDK ABI execution or VM state lifecycle.

## Internal Linux isolation receiver (#1266, #1267)

The verified lease now feeds the bounded
[ELF dependency qualifier](../../examples/native/console/research/linux-loader/qualification.md)
and the [actual glibc namespace receiver](../../examples/native/console/research/linux-loader/namespace.md).
One explicit delivery context shares a namespace across groups; distinct
deliveries remain independent even when their names and hashes match. Exact
absolute dependency-first mapping and link-map identity checks reject foreign
libraries; source leases remain held if a shared mapping has not retired.
Unsupported libc/host, unsafe or conflicting dependency graphs, loader resource
exhaustion and deferred cleanup have explicit failure diagnostics. This is the
internal receiver and foreign handle lifetime only. The public VM policy,
descriptor validation, extension dispatch and graphics integration remain
separate milestones; no musl fallback or native-code sandbox is claimed.

The internal Windows receiver is described in [Windows SxS receiver](../windows-sxs-receiver.md); public VM integration is separate.

See [qualified mapped exports](../native-extension-exports.md) for the non-invoking internal receiver lookup.

See [descriptor contract validation](../native-extension-contract.md) for the checked receiver before readiness.

See [per-instance state lifecycle](../native-extension-state.md) for the internal preparation and disposal owner.

## Extension availability and guarded calls (#1292)

Binding a name still does not select or load a variant. `callable(value)`
and a direct call use the same check: the independent VM extension policy,
the exact live module binding, immutable host facts, and the explicitly
supported ABI revision table. They do not extract files, open a library,
look up an export or execute an initializer. Unknown OS/runtime minima
cannot qualify; multiple compatible variants are ambiguous, not selected
by declaration order. A module group does not borrow availability from
any other group, even when names coincide.

Calls to an unavailable extension raise a catchable diagnostic identifying
module/version, group and key, with the reason: `--extensions off`,
no compatible platform, insufficient API revision, ambiguous variants,
or receiver not installed. A missing receiver is not a successful call.
Ordinary Goat functions and ordinary callable objects are unchanged.
The journal example above has unknown target minima; denying extensions
instead returns the independent `--extensions off` reason.

The internal tests supply explicit host facts, known minima, supported
revisions and a synchronous trusted fake receiver. Its argument values
remain rooted across GC, and direct and operator calls reach it once.
The support table and host facts are copied; a cold VM inherits policy
and host facts, not the receiver, its context or its supported API table.
This is a test seam only, not a native call frame or loader. Production
integration and actual extension execution remain separate steps.

## Exact extension delivery sidecar (#1304)

A validated graph owns immutable archive bytes and identity. Its separate
shared extension delivery owner retains that graph; it is not a mutable
field of the graph or a global hash cache. The owner resolves an exact
graph node, its exact container, and the group's canonical metadata name.
Two handles to this same owner share one code image per group. Independently
validated graphs, even byte-for-byte identical, must receive separate
owners. Each VM/group must own a distinct instance handle; aliases reuse
that instance. VM attachment and cold transfer of this owner are wired in
#1305, not here.

Creation and read-only query perform no extraction, mapping, initializer,
or variant selection. An absent group image is COLD. The query may return
OPENING while another caller is in the loader, READY after descriptor and
export checks, or FAILED with an independently owned copy of the primary
cause. No retry happens on querying a failure. A host explicitly configures
the owner with copied known platform facts, the real v1 table for the
controlled test, and a stable trusted extraction parent. Instance admission
requires an explicit allowed flag; the first call pin, rather than import
or query, opens code. A platform context is shared by all group images of
one exact container. No default production API or public callable readiness
is installed in this step, and no extension entry or initializer is invoked.

For teardown, each instance and each outstanding call pin must retain the
owner's lifetime. A last release while any instance or pin exists returns
BUSY without dropping ownership. After draining, unload precedes lease
release and context destruction. Other group images may be closed first
when a shared dependency defers a close; each retry round requires actual
progress. Failed unloading or directory cleanup returns its diagnostic,
retains the exact owner, and requires an explicit retry. Never remove the
files of live code, force unload a handle, or replace a primary open error
by a secondary unload/cleanup error. The later VM integration owns the
remaining cleanup obligation if a VM itself has already stopped.

The signal-controlled fixture uses non-executable fake bytes to check
OPENING, stopped waiter, late opener, one shared successful code handle,
independent delivery, copied failure, live-pin BUSY, and unload retry.
The controlled Linux/Windows checked-receiver fixture uses verified SDK
archives and only observes pin/handle identity and descriptor-gate errors;
the OS's ordinary mapping/constructor boundary is unchanged. It does not
activate an entry scope or invoke an export, state initializer, or Goat
callback. Public native() remains at its previous metadata-only stage.

## Snapshot ownership and residual extension cleanup (#1309)

Every primary or attached module snapshot retains a separate delivery
sidecar. A newly validated cold file receives a new owner; a cold clone
or a proven function origin transferred from an existing snapshot retains
the exact same owner. Equal bytes, names or mainHash do not imply common
ownership. The graph remains immutable and the existing per-VM
specialization loader's native_state is unchanged. Creation/attach only
allocates wrappers and retains references: no extraction or platform
loader operation. The saved/reexported function's exact declaring module,
not the consumer scope, resolves its sidecar and node. Managed extension
functions still cannot cross VM boundaries as parent-owned values.

The explicitly configured host must own a residual cleanup handle before
a snapshot can use a controlled extension receiver. The host remains alive
until every registered delivery and cleanup obligation is released. A
clone made before configuration observes the same sidecar and therefore
the same later host owner; it does not inherit a VM-local test callback.
The public CLI still has no production receiver or actual SDK call frame.

Snapshot teardown releases its graph/storage after all users. Unstarted
child release and transactional rollback can run under a parent's model
lock; they atomically drop shared references or last fully cold
allocations, never unload a library or remove its files. A last live
delivery or failed checked unload/cleanup is handed to the explicit host
owner with its exact pointer and owned diagnostic. New admission is
closed, but retained code pins remain valid for unwinding. The host
holds the verified graph, contexts and leases even after the VM is gone.
Its explicit retry detaches one batch, runs cleanup outside host and model
locks, and preserves the first failure and latest cleanup diagnostic
separately. Persistent failure is retained, not retried in a busy loop
or silently abandoned; host destruction reports BUSY until drained.
No global loader cache or forced deletion/unload is introduced.

Tests use actual snapshot/clone/attached-function transfer and rollback,
independent same-source cold file runs, and explicitly installed fake
receivers that never map native code. They hold a code-use pin beyond the
last VM, fail unload, substitute an owned cleanup root, restore it and
retry; the primary descriptor refusal is retained through later
cleanup failures. A cold last attachment with no pins is also reclaimed
under another model lock, with zero unload attempts until the explicit
host retry. Cancellable admission and actual public readiness remain
separate later leaves.

## Cancellable shared delivery setup (#1314)

The first admission of a group prepares its cold bundle and checked platform
context outside both the VM and delivery metadata mutexes. One node opener
publishes the context and one exact group image; other tickets wait on the
metadata condition, never on a held factory lock. No extraction or SDK service,
initialization or entry has happened at this boundary. A query during setup
remains COLD and reports zero code opens. Setup rejection is cached as FAILED
with zero code opens; the first diagnostic is owned and copied for each caller.
A group-local variant mismatch does not poison another group. A failed shared
context is a permanent refusal for that node; a retained partial context is
still owned until checked final teardown.

A setup ticket binds the exact delivery, node, container and canonical group
key; it is single-use and borrows a retained delivery held by the caller.
Cancellation signals the metadata condition even while a factory is blocked.
A stopped waiter returns STOPPED; a stopped opener still safely publishes the
shared result but receives no instance. Other VMs may use that result and their
separate instances. Ticket destruction follows all caller/cancel/observation
joins. Cancellation does not forcibly interrupt foreign setup. A VM must still
restore its model lock and recheck stop before publishing any result; that
boundary and the per-VM instance slot remain #1315, not implemented here.
An alias may accept exactly the installed immutable host facts, API, factory
and bound cleanup-owner identity, but cannot replace them. No default CLI
receiver, actual service table, state init, or native call is introduced.

The signal-driven tests stop a registered setup waiter before unblocking the
opener, stop the opener, and prove a live alias receives the shared result or
cached first refusal, with no extraction. They exercise group-local unavailable
API, retained and non-retained factory failure, explicit cleanup retry preserving
the original setup cause, mismatch configuration, and the
actual checked platform context constructor where supported (still no code
open). The outer fixture verifies that the constructor sentinel is not written.

## Controlled VM admission (#1315)

The admission host is explicitly configured before execution; it copies its
facts, revision-1 API prefix, factory and trusted parent path, and registers a
cleanup-owner obligation even before any delivery is used. It does not install
or inherit a public receiver. Ordinary CLI metadata and `callable` are
unchanged. The existing metadata-only fake receiver is still test-only.

Each VM owns an independent slot keyed by its exact declaring delivery,
node, container and canonical group. Aliases and reexports share that slot;
other VMs may share immutable delivery/image code, never the VM instance.
Slot preparation is published once. A rejected reviewed model boundary rolls
back the provisional slot without caching a false shared failure. A group
setup rejection keeps its exact owned diagnostic; later image failures use
#1314's shared setup and image cache. A differing host/table/parent/factory or
cleanup owner cannot replace the shared configuration.

The reviewed admission boundary roots the actual callable, receiver and
arguments, publishes the GC participant, installs the stop hook, accounts for
foreign work, and suspends/restores the exact execution-lock depth. Setup and
checked mapping occur outside the model and delivery mutexes. A held initializer
gate or unreviewed extra host frame is rejected without I/O in this controlled
leaf; actual initializer execution policy remains for #1149. Stop publishes
first, then marks all VM slots, cancels waiting tickets and stops ready images
under short metadata locks. It does not wait for foreign setup or mapping.
A late successful setup may remain shared, but a stopped VM gets no instance
or code-use pin. A result is rechecked after restoration and at pin release;
foreign-VM/thread pins cannot be consumed. VM teardown releases all slots before
module files and snapshot delivery references, transferring failed final cleanup
only through the #1309 host owner. No platform activation scope, SDK entry,
state initialization or disposal is performed by this leaf.

The signal-driven scheduler test uses actual two-worker CALL/operator aliases
reexported from a separate source file, explicitly installed controlled test
receiver, GC collection while both workers are published, exact depth,
initializer-gate and unreviewed-depth rejection, setup/late-opener cancellation,
open-waiter cancellation, cached setup/open errors, and zero result resurrection.
The checked Linux/Windows platform fixture uses actual VM snapshots, a shared
mapping with separate VM instances, a separate group, incompatible facts and
foreign pin rejection. It only maps and validates code through the existing
checked receiver and keeps the state COLD. It does not invoke SDK callbacks or
unrelated loader paths. Public actual readiness/call behavior remains #1306,
#1307, #1280 and #1149.

## Actual host ownership and lazy root (#1322)

The CLI supervisor owns the host capability and residual cleanup owner across
all registered executors. Actual supported OS/CPU/bitness/runtime facts and the
real immutable revision-1 service table are selected once; unsupported targets
remain unavailable. In this leaf the real host is inherited by new eligible
cold VMs, without copying controlled receivers or admission slots. The public
`callable` result remains false and pending execution does not load a group.
Policy denial and missing or ambiguous requirements win before any root request.

Only an explicitly reviewed internal compatible request may prepare the root.
The host creates one private temporary directory under the existing trusted
OS/user temporary parent, checks its identity, and retains it until the last
VM, preparation ticket and delivery cleanup obligation have retired. Linux
uses the existing private-directory permissions; Windows uses the existing
temporary parent's inherited access control. This is not isolation against
hostile code running under the same account or an untrusted temporary parent.
A stopped waiter is released independently; a late stopped creator may publish
the actual directory to a live waiter but receives no path. Failure is cached
and a replaced path is refused rather than removed. Explicit cleanup retries
preserve the cause and the retained obligation. At a terminal OS exit boundary
the CLI does not force-unload or overwrite the explicit Goat exit status.

There is no group setup, payload extraction, activation, state initialization or
SDK entry in this leaf. Actual readiness remains #1323 and invocation #1149.

## Actual internal host-backed admission (#1327)

A qualified CLI host now installs one immutable real admission configuration in
each eligible VM. Cold descendants retain the same host but get independent
configuration and slots; a controlled test receiver cannot replace the actual
host. The configuration retains its cleanup-owner obligation even before a
root exists. It copies the actual service table and checked platform factory,
not injected callbacks. The ordinary public dispatch is still metadata-only;
`callable` stays false and no import, query or default extension call loads or
extracts anything.

Explicit internal admission first checks policy, exact binding, the actual
variant and cached host/group status. The root is obtained via the existing
reviewed cancellable boundary, then its exact immutable path is published under
the restored VM lock. A refused boundary, policy denial or absent compatible
variant cannot create the root or poison a group. The purely observational
readiness query reports root and exact delivery image phases independently,
including COLD/OPENING/READY/FAILED/CLOSING, and owns copies of cached errors.
Root failure is host-wide; checked image failure is group-local. No lock waits
for foreign loader work. Waiters and stopped creators use the existing host and
delivery stop hooks; a late shared outcome never yields a pin to the stopped VM.

The actual checked receiver validates the descriptor and every declared export
before READY, rejecting a missing dependency or export permanently for that
group. Pins and snapshots preserve exact ownership. The signal-controlled
malformed-image fixture exercises two stopped root requests and a live alias;
the existing checked-platform fixture observes separate VM instances sharing
one mapping, independent image deliveries and groups, and cached failed
dependency/export. Neither enters an SDK function or initializes/disposes
state. The scope guard and public gate remain #1328 and #1329.
