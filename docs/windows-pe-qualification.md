# Static Windows DLL qualification (#1271)

This is the nonexecuting part of Windows extension isolation after the
[accepted SxS investigation](windows-dll-isolation.md). A real activation
context and DLL receiver are #1273. There is **no LoadLibrary, activation,
constructor, extension descriptor lookup or VM invocation** in this check.

Use the selected verified extraction lease. The module name, selected host
profile, primary DLL and every dependency basename/SHA-256 come from its
immutable container. Check the owned directory identity before and after
qualification, the exact extracted filename set, anchored no-link regular-file
reads and the original hashes before interpreting bytes. Inputs belong to
the producer but no caller-supplied replacement list is accepted by the lease
entry point. The result owns copies of the filenames, hashes, import records,
IAT RVAs and slot counts; no pointers into PE files remain. Release the graph
with `goat_windows_pe_clear_graph` after use; preserve the exact lease while
later mapping is active.

Supported proof scope matches the Windows 10 x86 MINGW32/MSVCRT and x64
MINGW64/MSVCRT or UCRT64 profiles. PE32 and PE32+ machine and word size must
match. Image/section headers, sizes and alignments, data directory table
and file-backed RVA ranges are checked without platform structs, unchecked
casts or reading into file overlays. Names must be exact case-insensitive
ASCII DLL basenames, not paths. ASCII is the tested PE import-name scope.
Unicode paths to the owned directory are already supported by extraction;
non-ASCII DLL basenames are unqualified until Windows codepage/case-fold
equivalence is established. This does not change which files the archive
can store.

The graph includes each static import's original basename, target file index
(or recognized system dependency), IAT RVA and number of pointer-width slots.
The terminated descriptor list, ILT/IAT initial equality, thunk boundaries
and import-by-name/ordinal records must all be valid. Writable IAT ranges
may not overlap other IATs or import metadata that would change the qualified
resolution while the loader reads it. A genuine unbound shared ILT/IAT is
supported. Evidence must be contained in the declared import/IAT directories,
as in the accepted MinGW fixtures. Base relocation blocks are bounded and their
writes cannot target headers or qualified import/IAT/export/resource/relocation
metadata; this prevents a malformed image from changing the graph before the
OS reads imports. Dependency-first order is computed for every declared file; unused
declared files are checked but marked unreachable. Cycles and duplicate
case-insensitive names fail closed rather than relying on a global name
search.

The narrow system exception follows the existing Windows 10 CRT requirement
classifier: `kernel32.dll`, the selected `msvcrt.dll` or `ucrtbase.dll` and
`api-ms-win-crt-*.dll` family (UCRT only). Names in these system families are
reserved and cannot be supplied by a bundle, even for the other CRT profile.
All other imports must resolve to the exact declared private set. The future
receiver must verify actual mapped private dependencies via resolved IAT
addresses, and exempt system addresses against the trusted host OS.
Name membership alone never proves a system address. This is not arbitrary
vendor DLL support or a guarantee of symbol/OS compatibility.

Embedded RT_MANIFEST resources, delay/bound imports, private export
forwarders, prebound/inconsistent tables, managed CLR metadata, malformed
ranges and unproved dependencies are rejected before any mapping. The checker
does not execute native callbacks, repair vendor imports, or trust an embedded
manifest. The technical reader bounds (matching the native requirements
inspector's resource scope) are 128 MiB per image, 64 declared files or import
descriptors, 96 PE sections and 65,536 import slots in total per image (and 65,536 relocation records).
The import/section limits prevent an unbounded inspection, not a Windows
loader capacity guarantee or new archive size policy. Symbol names are
bounded to 4,096 bytes. Unsupported inputs receive an explicit module,
file, dependency if known and reason; no partially checked graph is
published. File errors retain their own details. Independent read-only
calls have no shared mutable state.

This is a static proof for trusted verified files, not a universal PE validity
checker, process sandbox, proof against arbitrary native code, or protection
against hostile same-user filesystem modifications. Runtime SxS activation,
actual path/identity/IAT binding checks, per-thread restoration and cleanup
remain #1273; public invocation, descriptor validation, Windows graphics and
arbitrary dynamic late loads are separate work.

## Reproduction

```sh
ctest --test-dir build -R '^core.extension_pe_(graph|real)$' --output-on-failure
```

Portable synthetic vectors test all three profiles, valid case-insensitive
resolution, actual immutable ZIP extraction leases, hash substitution,
foreign/missing file, conflicting names, malformed offsets/sections,
case-sensitive archive records, embedded manifest, private forwarder,
delay/bound import, invalid thunk, shared ILT/IAT, IAT writes overlapping
another import's metadata, base relocation overwrite attempt, use of selected CRT versus unknown/system names,
cycle and unreachable declarations.

On Windows the `core.extension_pe_real` target compiles the accepted journal
→ badge → ink DLL sources for two kits; the qualifier checks A, B and A again
using separate verified containers (same bytes also remain separate).
The check reads the DLLs as data only. On Foundry19 the previous #1139 MinGW
x86/x64 Debug and Release fixture bytes were checked successfully, including
actual import tables, and GCC/Clang sanitizer portable vectors passed.
Fresh x86/x64 MinGW cross-builds of the production target and real fixture
executables also succeeded; their new DLLs were inspected locally. Cross-building
Windows executables is not execution by the Windows loader;
Windows runtime coverage remains mandatory in hosted CI.
