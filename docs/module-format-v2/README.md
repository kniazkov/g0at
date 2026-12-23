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

A valid descriptor with nonempty `extensions` is **not runnable or packable
by this step**. `goat build/run` validates its paths and then returns a nonzero
status with `Extension packaging is not yet supported.` before writing an
archive or executing the source. It cannot silently discard the declarations.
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
example (0, then output, then 1) is not executable yet. The current acceptance
is descriptor validation and explicit refusal to pack; no journal window or
Goat call is supported.

Verification: `core.json`, `integration.module_sources`, `integration.module_cli.basic`,
`format.schema.*`. Linux checks exercise source graph inventory, ready paths,
missing files and refused publication. Windows execution is verified only by
hosted CI; no runtime loading/ABI compatibility is claimed here.

[Русская версия](README.ru.md).

## Archive metadata and common identity (#1244)

[Module metadata schema v2](module.schema.json) is distinct from the build
descriptor. At this step the JSON API reads and writes declarations, but the
container reader, from-parts constructor and CLI still reject v2 extension
archives/execution; packaging and verification follow #1245 and #1134.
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
MSVCRT and UCRT stay distinct. Unknown required versions must not imply
compatibility when variant selection is implemented (#1136).

Each archive file record pairs the exact load name (including a Linux
SONAME suffix, e.g. `libSDL3.so.0`) with SHA-256. Names are confined to the
group/profile directory; duplicate or ASCII-case-colliding basenames among
the same variant's libraries are rejected, including the primary library.
Directories, source paths and malformed hashes are not accepted. This
metadata does not verify the file bytes yet.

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
computed via Python hashlib, round-trip and malformed metadata, plus refusal
by both container entry points. `format.schema.*` checks the generated schemas
without rewriting them. Actual archive files and loading are not verified by
this issue.
