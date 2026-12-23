/** @file experiment.c
 * @copyright 2026 Ivan Kniazkov
 * @brief A real Win32 loader probe for two independently packaged journal chains.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>

enum {
    path_size = 2048,
    hang_timeout_ms = 10000
};

typedef int (*number_fn)(void);
typedef int (*path_fn)(int, wchar_t *, DWORD);
typedef int (*callback_fn)(int (*)(void *), void *);

typedef struct bundle {
    wchar_t directory[path_size];
    HANDLE context;
    HMODULE journal;
    number_fn next;
    path_fn dependency_path;
    callback_fn callback;
} bundle;

static void fail(const char *operation, DWORD error) {
    fprintf(stderr, "%s (Win32=%lu)\n", operation, (unsigned long)error);
    exit(EXIT_FAILURE);
}

static void require(bool valid, const char *description) {
    if (!valid)
        fail(description, GetLastError());
}

static void join(wchar_t *out, const wchar_t *root, const wchar_t *leaf) {
    /* The fixture only accepts canonical absolute test directories and fixed leaf names. */
    size_t r = wcslen(root), n = wcslen(leaf);
    require(r + n + 2 <= path_size, "fixture path too long");
    wcscpy(out, root);
    out[r] = L'\\';
    wcscpy(out + r + 1, leaf);
}

static ULONG_PTR enter(const bundle *b) {
    ULONG_PTR cookie = 0;
    if (b->context)
        require(ActivateActCtx(b->context, &cookie), "activate bundle context");
    return cookie;
}

static void leave(ULONG_PTR cookie) {
    /* A cookie belongs to this thread and must be unwound in strict LIFO order. */
    if (cookie)
        require(DeactivateActCtx(0, cookie), "restore previous activation context");
}

static HANDLE current(void) {
    HANDLE context = NULL;
    require(GetCurrentActCtx(&context), "query active context");
    if (context)
        ReleaseActCtx(context);
    return context;
}

static bool own_files(const bundle *b) {
    static const wchar_t *const files[] = {L"journal.dll", L"badge.dll", L"ink.dll", L"late.dll"};
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i) {
        wchar_t candidate[path_size];
        join(candidate, b->directory, files[i]);
        DWORD flags = GetFileAttributesW(candidate);
        if (flags == INVALID_FILE_ATTRIBUTES
            || (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return false;
    }
    return true;
}

static void describe(bundle *b, const wchar_t *root, const wchar_t *name, bool direct) {
    wchar_t dir[path_size];
    join(dir, root, name);
    if (direct) {
        wcscpy(b->directory, dir);
    } else {
        const wchar_t prefix[] = L"Goat.Isolation.";
        wchar_t identity[80];
        require(wcslen(name) + wcslen(prefix) < sizeof(identity) / sizeof(identity[0]),
                "fixture assembly identity");
        wcscpy(identity, prefix);
        wcscat(identity, name);
        join(b->directory, dir, identity);
    }
}

static void open_bundle(bundle *b, const wchar_t *root, const wchar_t *name, bool direct) {
    if (name) {
        describe(b, root, name, direct);
        require(own_files(b), "bundle preflight rejected missing/non-regular DLL");
        wchar_t dir[path_size], manifest[path_size];
        join(dir, root, name);
        join(manifest, dir, L"host.manifest");
        ACTCTXW context = {.cbSize = sizeof(context),
                           .dwFlags = ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID,
                           .lpSource = manifest,
                           .lpAssemblyDirectory = dir};
        b->context = CreateActCtxW(&context);
        require(b->context != INVALID_HANDLE_VALUE, "CreateActCtxW");
    } else {
        wcscpy(b->directory, root);
    }
    wchar_t journal[path_size];
    join(journal, b->directory, L"journal.dll");
    ULONG_PTR cookie = enter(b);
    b->journal = LoadLibraryExW(journal,
                                NULL,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    DWORD error = GetLastError();
    leave(cookie);
    if (!b->journal)
        fail("LoadLibraryExW journal.dll", error);

    union {
        FARPROC raw;
        number_fn number;
        path_fn path;
        callback_fn callback;
    } proc;

    proc.raw = GetProcAddress(b->journal, "fixture_journal");
    b->next = proc.number;
    proc.raw = GetProcAddress(b->journal, "fixture_journal_path");
    b->dependency_path = proc.path;
    proc.raw = GetProcAddress(b->journal, "fixture_callback");
    b->callback = proc.callback;
    require(b->next && b->dependency_path && b->callback, "resolve same-named fixture exports");
}

static void close_bundle(bundle *b) {
    ULONG_PTR cookie = enter(b);
    BOOL ok = FreeLibrary(b->journal);
    DWORD error = GetLastError();
    leave(cookie);
    if (!ok)
        fail("FreeLibrary journal.dll", error);
    if (b->context)
        ReleaseActCtx(b->context);
    *b = (bundle){0};
}

static void path_matches(const wchar_t *actual, const wchar_t *dir, const wchar_t *leaf) {
    wchar_t expected[path_size];
    join(expected, dir, leaf);
    printf("%ls => %ls\n", leaf, actual);
    if (_wcsicmp(actual, expected)) {
        fprintf(stderr, "expected %ls, got %ls\n", expected, actual);
        fail("loader selected an unexpected DLL path", ERROR_SUCCESS);
    }
}

static void verify_paths(const bundle *top, const bundle *dependencies) {
    wchar_t found[path_size];
    require(GetModuleFileNameW(top->journal, found, path_size) > 0, "journal path");
    path_matches(found, top->directory, L"journal.dll");
    require(top->dependency_path(1, found, path_size), "badge path");
    path_matches(found, dependencies->directory, L"badge.dll");
    require(top->dependency_path(2, found, path_size), "ink path");
    path_matches(found, dependencies->directory, L"ink.dll");
}

static int next(const bundle *b) {
    ULONG_PTR cookie = enter(b);
    int value = b->next();
    leave(cookie);
    return value;
}

static void equal(int got, int expected, const char *description) {
    printf("%s: %d\n", description, got);
    if (got != expected) {
        fprintf(stderr, "expected %d, got %d\n", expected, got);
        fail(description, ERROR_SUCCESS);
    }
}

static void ordered(const wchar_t *root,
                    const wchar_t *plain_a,
                    const wchar_t *plain_b,
                    bool baseline,
                    bool reverse,
                    bool identical,
                    bool direct) {
    bundle first = {0}, second = {0};
    wchar_t const *left = direct ? L"direct-a" : identical ? L"copy-a" : L"side-a";
    wchar_t const *right = direct ? L"direct-b" : identical ? L"copy-b" : L"side-b";
    open_bundle(&first,
                baseline ? (reverse ? plain_b : plain_a) : root,
                baseline ? NULL : (reverse ? right : left),
                direct);
    equal(next(&first), reverse ? 2221 : 1111, "first");
    open_bundle(&second,
                baseline ? (reverse ? plain_a : plain_b) : root,
                baseline ? NULL : (reverse ? left : right),
                direct);
    verify_paths(&first, &first);
    verify_paths(&second, baseline ? &first : &second);
    equal(next(&second),
          baseline ? (reverse ? 1222 : 2112) : (reverse || identical ? 1111 : 2221),
          "second");
    close_bundle(&second);
    equal(next(&first),
          baseline ? (reverse ? 2223 : 1113) : (reverse ? 2222 : 1112),
          "first again");
    close_bundle(&first);
}

typedef struct late_binding {
    HMODULE library;
    number_fn marker;
} late_binding;

static late_binding open_late(const bundle *b) {
    ULONG_PTR cookie = enter(b);
    HMODULE library = LoadLibraryExW(L"late.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    DWORD error = GetLastError();
    leave(cookie);
    if (!library)
        fail("late bare-name load under activation context", error);

    union {
        FARPROC raw;
        number_fn number;
    } proc = {.raw = GetProcAddress(library, "fixture_late")};

    require(proc.number != NULL, "late export");
    wchar_t found[path_size];
    require(GetModuleFileNameW(library, found, path_size) > 0, "late DLL path");
    path_matches(found, b->directory, L"late.dll");
    return (late_binding){library, proc.number};
}

static void close_late(const bundle *b, late_binding binding) {
    ULONG_PTR cookie = enter(b);
    require(FreeLibrary(binding.library), "release late DLL");
    leave(cookie);
}

typedef struct transition {
    bundle *a, *b;
} transition;

static int return_error(void *data) {
    transition *t = data;
    require(current() == t->a->context, "nested A callback active context");
    equal(t->a->next(), 1111, "nested A next");
    return -23;
}

static int visit_b(void *data) {
    transition *t = data;
    require(current() == t->a->context, "outer A callback active context");
    ULONG_PTR b = enter(t->b);
    require(current() == t->b->context, "nested B active context");
    equal(t->b->next(), 2221, "nested B next");
    ULONG_PTR a = enter(t->a);
    int error = t->a->callback(return_error, t);
    leave(a);
    require(current() == t->b->context, "restore B after inner handled error");
    leave(b);
    require(current() == t->a->context, "restore outer A after B error return");
    return error;
}

static void nested(const wchar_t *root) {
    bundle a = {0}, b = {0};
    open_bundle(&a, root, L"side-a", false);
    open_bundle(&b, root, L"side-b", false);
    transition t = {&a, &b};
    HANDLE original = current();
    ULONG_PTR outer = enter(&a);
    equal(a.callback(visit_b, &t), -23, "callback error preserved");
    leave(outer);
    require(current() == original, "restore original context after callback");
    late_binding late_b = open_late(&b), late_a = open_late(&a);
    equal(late_b.marker(), 2, "late B dependency");
    equal(late_a.marker(), 1, "late A dependency");
    ULONG_PTR surviving = enter(&b);
    close_late(&a, late_a);
    close_bundle(&a);
    require(current() == b.context, "restore live B scope after unloading A");
    equal(b.next(), 2222, "B remains active after unloading A");
    leave(surviving);
    close_late(&b, late_b);
    close_bundle(&b);
}

typedef struct worker {
    const wchar_t *root;
    const wchar_t *name;
    HANDLE start, entered, release;
    int expected;
} worker;

static void await(HANDLE event) {
    DWORD result = WaitForSingleObject(event, hang_timeout_ms);
    if (result != WAIT_OBJECT_0)
        fail("event wait failed or deadlocked", result);
}

static DWORD WINAPI run_worker(void *arg) {
    worker *w = arg;
    await(w->start);
    bundle b = {0};
    open_bundle(&b, w->root, w->name, false);
    ULONG_PTR cookie = enter(&b);
    require(SetEvent(w->entered), "signal active context");
    await(w->release);
    require(current() == b.context, "thread-local activation context");
    equal(b.next(), w->expected, "worker chain");
    leave(cookie);
    close_bundle(&b);
    return 0;
}

static void threaded(const wchar_t *root) {
    HANDLE start = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE release = CreateEventW(NULL, TRUE, FALSE, NULL);
    worker w[2] = {{root, L"side-a", start, CreateEventW(NULL, TRUE, FALSE, NULL), release, 1111},
                   {root, L"side-b", start, CreateEventW(NULL, TRUE, FALSE, NULL), release, 2221}};
    HANDLE threads[2];
    require(start && release && w[0].entered && w[1].entered, "create synchronization events");
    HANDLE initial = current();
    for (int i = 0; i < 2; ++i) {
        threads[i] = CreateThread(NULL, 0, run_worker, &w[i], 0, NULL);
        require(threads[i] != NULL, "start worker");
    }
    require(SetEvent(start), "start both workers");
    for (int i = 0; i < 2; ++i)
        await(w[i].entered);
    require(current() == initial, "worker contexts must not change the main thread");
    require(SetEvent(release), "release both active contexts");
    for (int i = 0; i < 2; ++i) {
        await(threads[i]);
        CloseHandle(threads[i]);
        CloseHandle(w[i].entered);
    }
    CloseHandle(release);
    CloseHandle(start);
}

static void missing(const wchar_t *root) {
    bundle good = {0}, bad = {0};
    open_bundle(&good, root, L"side-b", false);
    equal(next(&good), 2221, "B loaded");
    describe(&bad, root, L"missing", false);
    require(!own_files(&bad), "missing transitive DLL must fail before loading");
    /* An explicit archive inventory check is independent of loader fallback rules. */
    equal(next(&good), 2222, "B is unchanged after A rejected");
    close_bundle(&good);
}

static void reload(const wchar_t *root) {
    bundle b = {0};
    open_bundle(&b, root, L"side-b", false);
    equal(next(&b), 2221, "B initial");
    for (int i = 0; i < 8; ++i) {
        bundle a = {0};
        open_bundle(&a, root, L"side-a", false);
        equal(next(&a), 1111, "A fresh local ink counter");
        close_bundle(&a);
    }
    equal(next(&b), 2222, "B remains loaded through A releases");
    close_bundle(&b);
}

int wmain(int argc, wchar_t **argv) {
    require(argc == 5, "usage: experiment MODE LAYOUT PLAIN-A PLAIN-B");
    wchar_t roots[3][path_size];
    for (int i = 0; i < 3; ++i) {
        DWORD n = GetFullPathNameW(argv[i + 2], path_size, roots[i], NULL);
        require(n > 0 && n < path_size, "absolute experiment directory");
    }
    const wchar_t *mode = argv[1];
    if (!wcscmp(mode, L"nested"))
        nested(roots[0]);
    else if (!wcscmp(mode, L"threads"))
        threaded(roots[0]);
    else if (!wcscmp(mode, L"missing"))
        missing(roots[0]);
    else if (!wcscmp(mode, L"reload"))
        reload(roots[0]);
    else {
        bool baseline = !wcsncmp(mode, L"plain-", 6), isolated = !wcsncmp(mode, L"side-", 5);
        bool direct = !wcscmp(mode, L"direct"), identical = !wcscmp(mode, L"identical");
        bool reverse = !wcscmp(mode, L"plain-ba") || !wcscmp(mode, L"side-ba");
        require(baseline || isolated || direct || identical, "unknown experiment mode");
        ordered(roots[0], roots[1], roots[2], baseline, reverse, identical, direct);
    }
    return EXIT_SUCCESS;
}
