# Linux extension library isolation, #1140

This research tests loader behavior outside the Goat VM. It does not choose or
implement a production loader. Namespaces resolve ELF names and symbols; they do
not isolate memory or make untrusted native code safe.

## Reproduce

On native Linux with Bash, a C11 compiler, libc development files and `readelf`:

```sh
CC=gcc bash examples/native/console/research/linux-loader/check.sh /tmp/goat-loader-result
# Or run after CMake configuration; no Goat build is required:
ctest --test-dir build -L linux-loader --output-on-failure
# With a real dynamically linked musl toolchain:
GOAT_TEST_LOADER=musl CC=musl-gcc bash examples/native/console/research/linux-loader/check.sh /tmp/goat-musl-result
```

The named output directory must not exist. Without an argument the harness uses
and removes its own temporary directory. Each claim runs in a fresh OS process.
The script clears development loader overrides; do not use `LD_LIBRARY_PATH` to
make the bundle pass. Default build uses `-fPIC -shared`, assigned `SONAME`,
`RUNPATH=$ORIGIN` on each consumer, and checks dependency edges via `readelf`. AArch64 uses inline atomics in
`libink.so` so the libc-free control does not gain a compiler runtime dependency.
Fresh processes are also used as a portability control only. Windows is #1139.

## Measured on Foundry19

Linux x86-64, Debian glibc `2.41-12+deb13u4`, GCC `14.2.0`, Clang `19.1.7`.
Musl tests used Debian packages `1.2.5-3.1~deb13u1`, unpacked into a private
sysroot; GCC `14.2.0` and the real musl dynamic interpreter ran the same control.
The first three digits identify journal, badge, ink; the final digit is the
atomic counter in ink. Entry addresses are resolved against each journal handle.

| Scenario | glibc `dlopen` | glibc `dlmopen` | musl `dlopen` |
| --- | --- | --- | --- |
| A → B → A, B closed before last call | 1111, 2112, 1113 | 1111, 2221, 1112 | 1111, 2112, 1113 |
| B → A → B, A closed before last call | 2221, 1222, 2223 | 2221, 1111, 2222 | 2221, 1222, 2223 |
| Same bytes in separately copied directories | not used as isolation | 1111, 1111, 1112 | not used as isolation |
| A → close → reopen A | 1111, 1111 | 1111, 1111 | 1111, 1112 |

- Using the journal's `RTLD_DI_LMID` for the extra library put both extensions
  into the same namespace. The two module bundles had distinct namespace IDs.
  A late `dlopen("liblate.so")` from each extra returned the local markers 1, 2.
  This covers an explicit call by namespace-resident code, not any system plugin.
- The ABI v1 test entry returned status and wrote into a host-owned cell through
  a callback. The extra library separately allocated and freed within its own
  libc, writing only bytes into the host buffer. No cross-libc allocation,
  libc handles, retained callbacks, or VM pointers were transferred.
- The worker entered B and blocked in a host callback, waiting at a barrier.
  The host closed A before releasing the worker; B returned through its still
  live stack with correct thread-local state. Main and worker TLS were independent.
  Parallel first loads resolved two private graphs, and A → host → B → A kept
  both module bindings and TLS intact.
- A bundle without `libink.so` failed even while the other bundle used its own
  `libink.so`; `dlerror` named the missing library and the healthy bundle worked.
- x86-64 glibc admitted **15 additional namespaces** for the small libc-free graph,
  **12** with libc and dynamic TLS, and **1** for the 1 KiB initial-exec TLS fixture.
  The next load reported either namespace exhaustion or static TLS exhaustion.
  A pure-graph slot was reclaimed under pressure and the TLS variants also reopened
  after cleanup. These measurements are not quotas or a promise of unmapping.
- Headless `dlmopen`/`dlsym` succeeded for system X11 `1.8.12`, Wayland client
  `1.23.1`, and Debian SDL3 `3.2.10` with its non-system dependencies privately
  unpacked. This only maps the libraries and finds a symbol. It does not test
  window creation, backends, SDL thread rules, or shutdown; those are #1177.

## Recommendation and limits

1. Treat glibc `dlmopen` with one namespace per loaded module as a candidate for
   supported bundles. Keep helpers and linked dependencies private. Use `RTLD_NOW |
   RTLD_LOCAL`, do not equate it with isolation under `dlopen`, retain handles
   through all live entries and cleanup, join owned threads, then retire in
   reverse order. No promise of capacity for an arbitrary dependency graph.
2. Do not silently downgrade to `dlopen` on musl, an incompatible loader, or
   exhaustion. Report the module, requested dependency, loader and specific
   cause; preserve working modules. Discard only the failing unpublished bundle.
   Do not assume constructors or arbitrary native side effects are reversible.
3. Source-built bundles can qualify a closed graph with unique loader names
   throughout, hidden exports, controlled late resolution, and no global state
   coalescing. Renaming only files does not cover `DT_NEEDED`, transitive names,
   versions, or late lookups. We did not prove this for arbitrary third-party SOs.
4. A separate OS process per bundle isolates identical names (fresh-process control
   passed on both loaders), but needs an explicit copied-value IPC contract,
   callback/thread and lifetime design, and user approval before changing the
   in-process semantics. Do not present it as a drop-in for pointer-bearing v1.
   Until an alternative meets the contract, fail closed with diagnosis rather
   than borrowing a dependency. Matching hashes verify bytes, not shared identity.

Use a compatible toolchain, same libc/architecture as the host and a bounded,
validated package graph; reject an unsupported dependency before publishing an
extension. Treat late loads and graphics backend discovery as separate
qualification points. [`dlmopen(3)`](https://man7.org/linux/man-pages/man3/dlmopen.3.html)
describes the GNU loader interfaces. The musl behavior here was measured rather
than inferred from glibc. See [coverage](../../coverage/linux-loader.md).
