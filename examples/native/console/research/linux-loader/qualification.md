# Linux static dependency qualification (#1266)

The verified selected extraction lease gives the reader the module name, actual
selected target, primary basename and immutable manifest hashes for every bundled
library. It checks the owned directory identity, exact set of filenames, anchored
regular-file reads and SHA-256 before interpreting the bytes. It does not load
code or call a constructor. A failure names the module, file, dependency when
known, and reason, with filesystem error detail when applicable. Failed graphs
are never published; successful graphs own copies of names, hashes, dependency
indices and an explicit dependency-first order. Clear with
`goat_linux_elf_clear_graph`; the caller retains the extraction lease while
subsequent loading/cleanup is in flight.

The reader uses little-endian ELF32/64 program headers and file-backed
`PT_DYNAMIC`/`DT_STRTAB`, not an optional section table. A selected profile
must match the ELF architecture and word size. Existing GBIN glibc profiles are
x86-64 and AArch64; ELF32 is also checked by portable synthetic vectors, not a new
GBIN Linux x86 profile. musl has no qualified namespace mechanism (#1140), so
qualification fails closed; there is no ordinary dlopen fallback. The reader
does not infer minimum OS/library versions or extend the archive format.

A qualifying static graph obeys these rules:

- A dependency's SONAME is exactly its declared basename, and each NEEDED name
  resolves to an exact declared filename or a known host glibc family name.
  The primary may omit SONAME if no other member references it.
- Names cannot redirect to paths or dynamic tokens. The only supported explicit
  RPATH/RUNPATH is exactly `$ORIGIN` or `${ORIGIN}`; dependency preloading must
  still use exact absolute files, not ordinary search. ELF filter/audit/config
  and extra global/nodelete/lifetime flags are unsupported.
- The narrow system exemption follows the existing native requirement inspector
  (libc.so.6, libm.so.6, architecture-specific ld-linux loader name). These are
  reserved, not bundled, and the next loader must verify their host resolution.
  Other libraries must be declared. No promise of arbitrary graphics plugins,
  late dynamic lookups, or system ABI/symbol-version compatibility.
- Duplicate names, cyclic graphs, missing/foreign files, invalid ranges and
  digest mismatches fail closed. Unreferenced declared files are checked but
  marked unreachable: the next loader must not initialize them merely because
  they are in the package.
- Qualification bounds are 128 MiB for one inspected image and 64 declared
  files/NEEDED records per file, matching the existing native requirement
  inspector's resource bounds. These are technical limits of this checked
  reader, not new GBIN format limits or guaranteed OS namespace capacity.
  An oversized file produces a bounded-read diagnostic, an oversized graph an
  explicit limit failure, without entering the OS loader.

This proves only a bounded static dependency plan for a trusted selected
bundle; it is not a general ELF validator, symbol-resolution proof or sandbox
against arbitrary code or hostile same-user filesystem modifications. Actual
namespace mapping, binding confirmation, multiple groups within a module,
unload and exhaustion/reuse are #1267. The receiver must consume the exact
verified lease/graph and keep the files stable. Native callbacks, VM operations,
graphics/late loads and runtime integration remain later work. The reader is
pure file inspection, independent calls use private state and separate outputs.

## Reproduction

```sh
ctest --test-dir build -R '^core.extension_elf_(graph|real)$' --output-on-failure
```

The portable vectors include ELF32, x86-64 and AArch64 ELF64, malformed/overflow
metadata, missing and substituted files, foreign name/path, duplicate names,
SONAME mismatch, cycles, invalid search path and musl refusal. GBIN fixtures
exercise immutable manifest-backed actual extraction. The Linux script compiles
the exact SDK journal/badge/ink chain twice with equal SONAMEs and different
markers, then copies A to a new directory. Each plan is journal→badge→ink; the
topological order is ink, badge, journal. Constructor sentinel remains absent.
The same-byte copy qualifies independently, without shared mutable state. Linux
x86-64 glibc locally executed; other hardware, real musl and Windows portable
vectors require hosted evidence. No Windows DLL or Linux SO has been loaded by
this qualification test. Full `loader` mode is still a scaffold.
