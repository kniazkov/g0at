# Isolated Linux extension image receiver (#1267)

The internal receiver consumes a borrowed, live verified extraction lease.
Create one namespace context for one explicit immutable delivery container;
all groups of that delivery share it. A different container, even with the same
name, bytecode, hashes and native library bytes, is a different delivery.
The context is allocation-only until an allowed image call. It does not add
a public VM entry or execute extension functions on import. The #1142 image
owner keeps its lease, call pins and per-VM instance handles; the receiver never
owns VM pointers. The caller holds the exact container until every image
and then the namespace context is destroyed.

Only native glibc Linux with a matching qualified profile is implemented.
musl and other hosts return an unsupported diagnostic, with no `dlopen`
fallback. The #1266 reader qualifies the exact immutable declarations and
extracted byte hashes before mapping; unreferenced bundled files are not
eagerly loaded. Under the trusted host/OS/owned stable directory contract:

1. Bind the resident host glibc loader as an explicit namespace anchor. Identify
   system files by actual base-process mapping and canonical path/file identity,
   not by a basename search. Pre-bind libc and libm if the qualified static graph
   requires them in dependency order (libm may be a verified ordinary file beside
   resident libc if not already mapped in the base). Keep the **original
   loader-reported path spelling** for the OS open: on Foundry19 glibc 2.41,
   explicitly loading ld-linux through its canonical /usr/lib alias, then libc,
   crashed with SIGFPE; opening the actual resident /lib64 alias succeeded.
   Canonicalization remains mandatory for the identity comparison, not path
   substitution.
2. Open reachable libraries by exact absolute path using `dlmopen`,
   `RTLD_NOW | RTLD_LOCAL`, in dependency-before-consumer order. The first
   mapping creates a namespace; all subsequent groups use the same LMID.
   After every mapping, compare actual link-map paths and identities and the
   namespace ID against the registered files and trusted system objects.
   A foreign/mismatching mapping prevents publication; no ordinary search
   is used to fix a failed binding. Native constructors may already have run
   on a mapping attempt: arbitrary native effects are not transactional.
3. Within that namespace, the same declared filename and digest shares one
   mapping and its mutable static state. Different bytes with the same name
   cannot coexist safely in this loader namespace and produce a named conflict
   before mapping the new graph. Distinct module contexts may freely have
   matching SONAMEs and different bytes.

The internal global mapping lock avoids concurrent registry/namespace ID
mutation and GLIBC mapping races. It is not held during ordinary SDK calls.
A VM caller must obey #1019 (foreign activation pin, release VM execution lock);
constructors and destructors must not reenter this receiver, retain VM
references or perform untracked late loads. Late dlopen, symbol/version and
descriptor validation, per-instance extension state initialization and
graphics/backend qualification are separate checklist work. Do not present the
limited static plan as arbitrary ELF correctness, hostile loader-environment
security or an operating-system sandbox.

## Teardown

Each group claims mapped graph entries in load order, releases in reverse.
A group image cannot unload with active calls/dispose pins. Closing a group
releases its graph claims once; shared mappings remain live until their last
claim. When another group still references a mapping sourced from the first
group's lease, that first close explicitly reports deferred lease cleanup
(using the checked-close retry contract of #1142), preserving the image and
its extracted files. The other group continues. Retire the other group(s),
then retry the deferred close; do not spin-retry or report completed unload.
The reverse open order produces the same outcome.

When the last claim closes, inspect the live anchor's actual link map before
releasing the source lease. A retained user mapping (e.g. pending TLS destructor)
keeps a cleanup obligation; only `RTLD_NOLOAD` may retain a still-present
handle, and a later explicit retry may retire it. The loader anchor stays
until user mappings are gone. Close host handles in reverse then reset the
namespace; no assertion that arbitrary libc/TLS graphs free all OS resources.
Destroying a context with active handles/cleanup obligations fails without
discarding ownership. A failed open includes module, dependency and cause;
a failed cleanup preserves its own diagnostic. Partial failed initialization
or constructors are not silently retried under a different library path.

## Reproduction and local evidence

```sh
ctest --test-dir build -R '^core.extension_namespace$' --output-on-failure -V
```

The real SDK A/B chains use the same SONAMEs, with an ambient
`LD_LIBRARY_PATH` pointing at B; A/B/A returns 1111,2221,1112 and the
reverse order returns 2221,1111,2222. B continues after A closes, including a
real SDK call blocked on a host callback barrier. Two identical-byte, identical
module-name containers still have independent counters. Two groups share one
namespace and common dependency count: 1111,1112,1113, including simultaneous
first entry and deferred source lease cleanup in either order. A conflicting
group, wrong exact delivery, and replaced hash-valid-format but hash-wrong SO
are denied; nested A→B→A preserves both chains. The real libc constructor and
libm function execute only after permitted mapping. No VM integration is implied.
On Foundry19 Debian glibc 2.41 x86-64 the libc-free fixture admitted 15 live
namespaces; the next failed with the loader's own capacity diagnostic. Releasing
one allowed a fresh chain with first result 1111; no fixed quota is promised.
The complete fixture closes every owner, removes every extraction directory
and checks no suspended handle is discarded. Concurrency uses barriers, not
sleep. Local GCC Debug and optimized Clang ASan/UBSan/LSan tests passed. A genuine
dynamically linked musl 1.2.5 build ran all three namespace/ELF qualification
tests, including the unsupported verified-container refusal; no SO loading was
attempted there. Windows DLL loading and other architecture/glibc versions
remain hosted checks, not claimed here. Full console `loader` remains scaffold
until its public VM and example milestones are implemented.
