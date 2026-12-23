# Goat build descriptor v2 (#1131)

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
  and unknown fields are checked before any file discovery. Signatures and
  effects in object form belong to #1132 and are not yet accepted.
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

## Copyable descriptor prototype

```sh
cmake -S examples/native/console/journal -B build/journal -DGOAT_INCLUDE_DIR="$PWD/include" -DGOAT_EXTENSION_PROFILE=linux-x86_64-gnu
cmake --build build/journal
```

The single cache variable `GOAT_EXTENSION_MIN_API_REVISION` populates both the
C descriptor macro and `build/journal/journal.gmod`. The output library path
matches the generated descriptor. On Windows use the matching MinGW profile,
not a host alias. The Goat binding and C entry are marked prototypes; the
entry intentionally returns `GOAT_EXT_EXTERNAL_ERROR`. Do not expect a
journal window or call it in Goat yet.

Verification: `core.json`, `integration.module_sources`, `integration.module_cli.basic`,
`format.schema.*`. Linux checks exercise source graph inventory, ready paths,
missing files and refused publication. Windows execution is verified only by
hosted CI; no runtime loading/ABI compatibility is claimed here.

[Русская версия](README.ru.md).
