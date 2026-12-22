# Experimental isolation of same-named Windows DLLs

This is a pre-VM research harness for [#1139](https://github.com/kniazkov/g0at/issues/1139)
and [#1010 §106](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947036106).
It does not load an extension into Goat or change the archive format.

## Run and read the results

Run from the repository root in an MSYS2 MINGW32, MINGW64 or UCRT64 shell
with GCC, CMake and MinGW Make installed:

```sh
cmake -S test/windows_isolation -B "build/Windows DLL probe" \
  -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build "build/Windows DLL probe" --parallel 2 --target windows_dll_isolation
ctest --test-dir "build/Windows DLL probe" --verbose --no-tests=error
```

The Windows CI matrix runs the same standalone probe on both Debug and Release.
Each CTest case starts a fresh OS process, and verbose output records paths
returned by Win32, not the paths guessed from names. A failed operation reports
its Win32 error; a wrong binding reports both paths or both marker values.
The experiment passed **10/10** in each of the six GitHub-hosted
Windows Server 2025 x64 jobs (10.0.26100) on 2026-12-22. The fixture
architecture differs from the runner architecture in MINGW32:

| MSYS2 profile | Fixture architecture | Debug log | Release log |
| --- | --- | --- | --- |
| MINGW32 | x86 | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862861043) | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862861128) |
| MINGW64 | x64 | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862860866) | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862860894) |
| UCRT64 | x64 | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862860872) | [10/10](https://github.com/kniazkov/g0at/actions/runs/51120022120/job/157862861116) |

These results cover the hosted runner build and the tested toolchains, not
every Windows version. Linux verification separately cross-built x86 and x64
PE files in Debug and Release and inspected their import tables; it did not
exercise the Win32 loader.

| Case | Observed on those Windows profiles |
| --- | --- |
| `plain-ab` / `plain-ba` | With full paths but without redirection: 1111, 2112, 1113 / 2221, 1222, 2223. The second top-level DLL keeps its own path but both imports resolve to the first directory. |
| `side-ab` / `side-ba` | Private SxS assemblies: 1111, 2221, 1112 / 2221, 1111, 2222. The second chain has its own paths even when both sets are resident. |
| `direct` | Compare an external activation manifest that lists files directly, without a dependent assembly, against the same A, B, A isolation assertion. |
| `identical` | Two distinct identities and directories copy the same PE bytes: 1111, 1111, 1112. Byte identity does not pool writable state. |
| `nested` | A → host callback → B → A, propagate a sentinel error, restore B, A, and the original activation context. Then load `late.dll` by name from B and A and call B again after freeing A. |
| `threads` / `reload` | Parallel first loads and overlapping active contexts, ordered with Win32 events; second control unloads and reloads A eight times without resetting B. Timeouts detect hangs, not race ordering. No process-wide capacity is inferred from this small sample. |
| `missing` | B is already loaded; the incomplete A inventory fails before creating a context or loading any A code. B's counter proceeds without a substituted dependency. |

The journal imports `badge.dll`, which imports `ink.dll`. The two builds
export the same names. The first three digits identify journal, badge and ink;
the fourth is the ink DLL's process-local counter. For example, 2112 means
B's journal called A's badge and A's ink for the second time. The fixture uses
Win32-exported absolute module paths to independently check this interpretation.
Relative to the printed experiment root, baseline B used
`plain-2/journal.dll` with `plain-1/badge.dll` and `plain-1/ink.dll`;
with private assemblies its three paths were all under
`side-b/Goat.Isolation.side-b/`. The missing test proves the fixture's
inventory gate, not how the bare OS loader acts if that gate is bypassed.

## Packaging and candidate design

A separate directory and a full entry path do not constrain transitive
imports. Microsoft documents that the
[loaded-module list](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order)
can resolve dependencies by name before directory search, while SxS activation
redirection precedes it. Keep the two mechanisms distinct.

The experiment assembles this layout for each private set (architecture in the
manifest is `x86` or `amd64`, version is `1.0.0.0`):

```text
side-a/
  host.manifest                         -> depends on Goat.Isolation.side-a
  Goat.Isolation.side-a/
    Goat.Isolation.side-a.manifest      -> lists four DLL basenames
    journal.dll  badge.dll  ink.dll  late.dll
```

The assembly identity does not collide with any DLL basename. The harness
copies existing DLLs unmodified and checks byte equality via SHA-256 before
running; it neither relinks vendor imports nor modifies PE resources. The
direct-manifest comparison instead puts `host.manifest` next to the files
and lists them there. See Microsoft's
[assembly searching sequence](https://learn.microsoft.com/en-us/windows/win32/sbscs/assembly-searching-sequence),
[assembly manifests](https://learn.microsoft.com/en-us/windows/win32/sbscs/assembly-manifests)
and [activation context API](https://learn.microsoft.com/en-us/windows/win32/sbscs/using-the-activation-context-api).

Both activation layouts worked in the measured profiles. Prefer private
assemblies for the next implementation step because the separate dependency
identity makes the bundle inventory explicit: generate a deterministic, distinct identity per
module/platform bundle, not per file hash; parse the validated archive manifest
and extract only its declared closure into a private directory. Validate names
case-insensitively and reject colliding, missing, malformed, or substituted
inputs before invoking Windows. Full resolved paths in these test fixtures are
diagnostics, not a hardened file-identity checker. A production extractor also
needs its own canonical path, reparse-point, and TOCTOU policy. Do not silently
fall back to another loaded DLL. Report the module, dependency, and Win32 reason.
Embedded vendor manifests, delay imports beyond the controlled late load,
foreign threads outside the activation scope, and system/API-set DLLs are
not admitted by this experiment. If SxS cannot cover a class of bundles,
investigate deterministic import rewriting (it changes PE bytes/signatures)
or a separate process (different ABI and state model) before enabling it.

The host owns the context handle and module reference and releases them after
the last invocation. Activation cookies belong to the calling OS thread and
unwind in reverse order even on a reported callback error. No DLL can be
unloaded while its function is on the stack. The fixture does not test
hard cancellation, arbitrary exceptions across native frames, or extension
worker shutdown. It allocates no cross-DLL objects. Name isolation is not
security isolation for arbitrary native code; module-lazy loading and VM
lifetime management are later checklist items.
