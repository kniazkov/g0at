# Stream contract verification

[Checklist #672](https://github.com/kniazkov/g0at/issues/672) · [English guide](book/en/13-builtins.md#stream-prototypes) · [Руководство](book/ru/13-builtins.md#прототипы-потоков)

The table maps each implementation step to the behavior a regression should catch.
Numbers in the PR column refer to merged changes in kniazkov/g0at. Test names ending
in `.*` denote CTest families. Source paths start at the repository root.
The [cleanup boundary audit](internals/en/resource-bytecode-boundary.md) gives
the individual VM, native and host entry cases for step 03.

| Step and issue | PR | Contract and implementation | Regression |
| --- | --- | --- | --- |
| 01 #677 | #704 | Blocking a finalizer under the execution lock stalls unrelated work. [Investigation](internals/en/resource-finalization.md) | `core.resource_finalization.*` reproduces last release, return, exception, cycle and shutdown |
| 02 #678 | #705 | ByteArray mutations are indivisible. Pair and self operations preserve the selected bytes in `src/model/byte_array.c` | `core.byte_array_concurrency.*` |
| 03 #679, #706, #710 | #709, #713 | Detached cleanup batches and one close claim per resource. Active operations finish first in `lib/resources` | `core.resource_cleanup.*`, `core.resource_control.*` |
| 03 #707, #711, #712, #715, #716, #721 | #714, #719, #722, #725, #726 | Publish roots before leaving execution. Drain at reviewed VM and native boundaries, including failure, cancellation and fallback | `core.resource_boundary.*` |
| 03 #717, #728, #731 | #729, #732, #735, #736 | Startup and nested callbacks preserve live frames. Unreviewed reentry cannot drain | `core.resource_boundary.startup.*`, `core.resource_reentry.*`, `core.resource_callback.*` |
| 03 #718, #738, #741, #744 | #739, #742, #745, #748, #750, #752 | Module entry, initializer pause, operator, constructor and import boundaries protect live roots | `core.resource_module_entry.*`, `core.resource_initializer.*`, `core.resource_operator.*`, `core.resource_import.*` |
| 03 #708 | #779 | Sweep and shutdown detach resources once, independent of graph order in `src/vm/gc.c` and `src/model/process.c` | `core.resource_lifecycle.*` |
| 04 #680 | #784 | Prototype membership, capability snapshots, closed state, read-only flush and repeated close in `src/model/stream.c` | `core.stream_contract` |
| 05 #681 | #786 | Count, byte and range checks, short reads, EOF, source snapshots, short writes and partial failure in `src/model/byte_stream_io.c` | `core.stream_contract` pauses a write while its array changes |
| 06 #682 | #792 | Independent cursors over live storage, independent read results, overlap, shrink, growth and zero fill in `src/model/byte_array_stream.c` | `core.functional` case `byte_array_stream` |
| 07 #683 | #793 | Validate path, omitted mode, flag combinations and permutations before opening in `src/model/file_open_arguments.c` and `lib/files/file_open_mode.c` | `core.file_open_arguments` |
| 08 #684 | #796 | OS-level exclusive creation, append across handles and permission failures in `lib/files/file_backend.c` | `core.unit` in `test/src/unit/test_file_system.c`, `integration.file_stream` |
| 09 #685 | #800, #804 | Independent open handles, binary data, requested rights, EOF after growth and cleanup between commands in `src/model/file_stream.c` and `src/cli/launcher.c` | `integration.file_stream`, `core.resource_lifecycle.interactive` |
| 10 #686 | #806 | One byte position for read/write, origin and overflow checks, holes and append after seek | `integration.file_stream` |
| 11 #687 | #809 | Returning or escaping a file preserves it. Last release, unwinding and collection close it silently | `integration.file_stream_lifetime` |
| 12 #688 | #813 | Strict UTF-8 and ASCII, split scalars, NUL, BOM and malformed tails in `lib/strings/stream_codec.c` | `core.unit` in `test/src/unit/test_stream_codecs.c` |
| 13 #689 | #817, #819 | Character types, encoding aliases, current source position, ownership and direct source operations in `src/model/encoded_stream.c` | `core.stream_contract`, `integration.file_stream` |
| 14 #690 | #823 | Count scalars, preserve CR and LF, stop at the requested boundary, retry after EOF in `src/model/byte_stream_io.c` | `integration.file_stream` |
| 15 #691 | #825 | Validate the entire string before writing. Apply per-view endings only to writeLine | `integration.file_stream` compares platform bytes, `core.stream_contract` checks partial writes |
| 16 #692 | #827 | Return immediately on CR, defer one LF, keep later decoding errors for the next read | `core.stream_contract`, `integration.file_stream` |
| 17 #693 | #830 | Flush before close, attempt close after failure, report the first error and keep both objects closed | `core.stream_contract` injects both failures and races close against a write |
| 18 #694 | #832 | View destruction closes a still-referenced source. Automatic errors preserve the original exception | `core.stream_contract`, `integration.file_stream_lifetime` |
| 19 #695 | #836, #840 | One object per process channel, binary redirection, shared unread bytes, independent output locks and capability detection in `src/model/standard_stream.c` | `core.standard_stream_backend`, `core.stream_contract`, `integration.standard_stream` |
| 20 #696 | #843 | Detect consoles, preserve surrogate pairs, flush before Unicode output and keep redirected bytes intact in `lib/files/standard_stream_backend.c` | `core.console_io` simulates UTF-16 transfers and faults. `integration.standard_stream` checks real redirection |
| 21 #697 | #845 | Convert before locking, serialize text and system EOL through final flush, accept println() in `src/builtins/print.c` and `println.c` | `core.console_io`, `core.gc_io.*`, `integration.standard_stream` |
| 22 #698 | #847 | Flush open stdout before reading, release it before waiting, serialize input with byte reads and distinguish EOF from empty lines | `core.gc_io.*`, `core.console_io`, `integration.standard_stream`, `native.interactive`, `core.analysis` |
| 23 #699 | This audit | [Executable book example](book/examples/13-streams.goat) and non-seekable UTF-8 view | `integration.file_stream`, `core.stream_contract` |

## Reproducing the checks

After building the test executables, run these commands from the repository root.
Replace `build` with the configured build directory.

```sh
ctest --test-dir build --output-on-failure -L 'resource-finalization|byte-array-concurrency|resource-cleanup|resource-control|resource-boundary|file-system'
ctest --test-dir build --output-on-failure -R '^core[.](unit$|analysis$|functional$|gc_io[.])|^native[.]interactive$'
```

The Linux and Windows Debug integration jobs select the file and console tests
by the `integration` label. The resource jobs cover the synthetic backend in
[test/src/component/stream_contract_testing.c](../test/src/component/stream_contract_testing.c).
Its line source has no file or position callback. It offers one byte per transfer
and withholds LF until the caller has received the line ending in CR. Its writer
accepts at most two bytes at a time. The test compares the full UTF-8 payload and
CRLF, including a four-byte scalar split across writes.

A console driver simulation cannot establish terminal rendering or keyboard
behavior. On a real Windows console, run the following program, enter `Ж😀` and
press Enter. Expect the same two characters on the next line. Redirect the same
UTF-8 input to check the byte path separately. No code page change is required.

```goat
println(input());
```

## Inherited Windows disk cursor / Общий курсор унаследованного файла в Windows

The standard stream objects of separate VM instances remain independent owners,
with independent resource lifetimes. On Windows, their duplicated host **disk**
handles can nevertheless share the operating-system file cursor (including
`stdout` and `stderr` when redirected to the same descriptor). The native
backend serializes the full position operation and individual reads/writes on
these inherited disk handles, including the zero-offset seekability probe.
Private file handles, pipes and consoles do not use this guard. Separate public
seek and transfer operations are not an indivisible transaction across VMs.

Verification for [#1381](https://github.com/kniazkov/g0at/issues/1381):
`core.standard_disk_cursor` runs an actual Win32 alias/guard control and
numbered binary records with competing position probes. An intentionally
unguarded raw Win32 comparison reports the observed record counts; a clean raw
run is not evidence that scheduling can never lose a record. The existing
`process_start` case still requires all three output lines. A separate
`process_start_labels` case checks distinct VM outputs and the direct, file,
descendant and explicit-exit completion statuses through the usual native-mode
matrix. This distinguishes a missing line from a failed child without changing
the original no-wait scenario.

У разных VM остаются независимые объекты, владеющие стандартными потоками, и
независимое время жизни их ресурсов. В Windows дубликаты унаследованных
**дисковых** дескрипторов могут, однако, иметь общий курсор ОС, в том числе при
перенаправлении stdout/stderr в один файл. Нативный слой сериализует целую
операцию позиционирования и отдельные операции чтения/записи этих дубликатов
(включая проверку возможности позиционирования с нулевым смещением).
Обычные независимо открытые файлы, каналы и консоли эту блокировку не используют.
Два отдельных публичных вызова позиционирования и передачи не образуют общей
атомарной транзакции между VM.

Компонент `core.standard_disk_cursor` проверяет реальное владение общим
курсором, сигнальное управление конкурирующими операциями и точное множество
записей. Неограждённый контроль Win32 сообщает фактически наблюдаемый результат;
отсутствие сбоя в одном таком прогоне не доказывает отсутствие гонки. Исходный
`process_start` по-прежнему обязан выводить три строки, а отдельный сценарий
`process_start_labels` проверяет осмысленные метки и коды завершения четырёх
дочерних VM через обычную матрицу нативных режимов.
