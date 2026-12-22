# Process exit and cleanup / Завершение процесса и очистка (#207, #230)

## Language boundary / Граница языка

- Top-level `return` throws `Exceptions.RETURN_OUTSIDE_FUNCTION`, including in
  the directly launched file. It is an ordinary exception, not successful file
  completion or process exit. Its expression is evaluated before the check.
- `exit(code)` accepts exactly one integer in `0..255`, without coercion,
  truncation or modulo arithmetic. Invalid arity, type or range throws
  `Exceptions.INVALID_ARGUMENT` before reserving an exit code.
- `thread_t.initialization_depth` describes dynamic include/import initialization,
  including indirect calls and native host callbacks. A valid exit in that
  context throws `Exceptions.EXIT_DURING_INITIALIZATION`; ordinary catch/finally
  and cached initialization failures still apply. The same ready library
  function called outside initialization can terminate the whole process.
- The directly launched entry file is ordinary execution, not an imported
  initializer. Its completion leaves other program threads alive; descendants
  may create more threads and make their first native calls. Snapshots, ready
  entry declarations and loaded libraries outlive every program thread.

## Explicit termination / Явное завершение

`submit_exit_request` checks the argument and initialization state, then calls
`process_exit_request` (`lib/process/process_exit.h`), which never returns. Its
`process_exit_select`/`process_exit_selected` arbiter uses one atomic encoded
state/status, independently testable without terminating a process.

After successful language checks, one atomic transition selects the process exit
code. Its winner owns termination; other callers cannot overwrite the code,
restart cleanup, extend the deadline or return to user code. Both zero and 255
are ordinary valid statuses; a race between zero and seven allows either, never
a third result. Rejected calls do not reserve a status.

A valid exit never returns through `run`, `run_module_file` or their host. It does
not unwind user catch/finally, wait for worker/native completion, free VM objects,
unload DLL/SO, invoke C `atexit` handlers or write a deferred native report.
Nonreturning native loops and blocked native calls cannot retain the process.
Already performed effects are not rolled back or replayed on the VM.

`process_t.exit_requested` and `exit_code` remain a separate host-cancellation
mechanism used by embedding/testing code. They are not the atomic arbiter for a
language exit and do not provide its OS-wide termination guarantee.

После проверки языка единственный атомарный переход фиксирует код завершения.
Повторные вызовы не возвращаются в пользовательский код, не меняют код и не
запускают завершение повторно. Ошибочный вызов и вызов из инициализатора остаются
обычными исключениями и не резервируют код. Допустимый exit завершает весь
процесс, не дожидаясь других потоков или возврата из native. Он не возвращается
к хосту: нет последующей записи native-отчёта, пользовательских finally,
деструкторов VM или ручной выгрузки библиотек из-под работающего кода.

## Output deadline / Срок сброса вывода

The winner attempts to flush stdout and stderr with **one common one-second
monotonic budget**. Lock acquisition, writes and both streams share that budget.
An independent watchdog is prearmed by `process_exit_prepare` during process
creation, with bounded readiness before native code can hold the Windows loader
lock. Exit creates no
thread. The watchdog enforces the deadline even if the flushing thread is blocked
inside the C library or OS. Early completion terminates immediately, without waiting out the second. Errors or incomplete output retain
the selected code; no potentially blocking warning is emitted to stderr. If
watchdog preparation failed or was omitted, exit immediately terminates with the
selected code rather than risking an unbounded flush. POSIX flushing blocks
SIGPIPE on that thread so a closed output pipe cannot replace the selected status.

Сброс stdout и stderr ограничен одной общей секундой монотонного времени,
включая ожидание блокировок и запись. Сторожевой поток заранее запускается при
создании процесса, до входа в native; в самом exit поток не создаётся. Он прерывает процесс даже при зависшем сбросе.
Если подготовка сторожевого потока не удалась, exit завершается сразу с выбранным
кодом без попытки потенциально неограниченного сброса. При быстром сбросе остаток
секунды не выжидается. Потеря части вывода при таймауте допустима; ошибка или таймаут не
меняет выбранный код. Дополнительное предупреждение в заблокированный stderr
не записывается.

## Native boundary / Нативная граница

The host service tables provide an optional size-checked `request_exit` tail.
Existing mandatory prefixes and value layouts stay unchanged. The service
retains exact argument count/type/range and the owning thread's dynamic
initializer context, captured before releasing the model lock. In the legacy
process-wide mode, valid exit does not return. The first rejection records an error code in the outer call state.
A subsequent request cannot override it or terminate the process. The VM sets
the thread exception only after the adapter returns and the lock is restored.
A rejected request returns the
host-exception status, and the adapter must immediately propagate it without
further effects; the host raises the original Goat exception, never retries on
VM. Exit-containing code that is not safely supported by code generation remains
on the VM; generated code must never substitute a private C/OS exit.

Нативный ABI использует дополнительный хвост таблицы сервисов `request_exit`,
наличие которого проверяется по размеру. Обязательный префикс и формат значений
не меняются. Проверки аргументов и контекста выполняет общий механизм хоста.
Перед входом в нативный код хост запоминает, идёт ли инициализация. Сервис
сохраняет код первого отказа в контексте вызова. Последующий запрос не может
заменить ошибку или завершить процесс. VM устанавливает исключение потока
после возврата из адаптера и восстановления блокировки.
При отказе адаптер сразу передаёт статус исключения хоста наружу,
не продолжает эффекты и не запускается повторно на VM. Неподдерживаемый генератором
вызов остаётся на VM, а не заменяется самостоятельным C exit.

## One cleanup owner / Один уборщик

Reuse `cleanup_service_t` from #245 for both temporary `.goat` compilation and
`.gbin` extraction. Readiness is confirmed before any temporary compiler/file or
library loading operation. Startup failure is sticky: auto warns once and uses
VM globally; required fails terminally. Its separate one-second readiness budget
is not the output-flush budget.

The independent cleaner already observes the actual owner process identity.
Neither normal completion nor exit sends it a second shutdown request or waits
for it. Only after owner death does it stop any owned compiler descendants and
remove temporary files. On explicit exit the OS owns loaded-library release;
normal host destruction occurs only after all program threads finish. Saved
`.gbin`/libraries are not cleanup-owned. Cleaner failure never changes the
selected exit code; after a confirmed cleaner dies, the program continues and
removal is no longer guaranteed. No compensating deletion under running code is
allowed.

Используется только общий уборщик #245. Он наблюдает за фактической смертью
процесса Goat и затем удаляет временные файлы; до смерти владельца каталог
остаётся доступен. Exit не запускает второго уборщика, не передаёт повторное
задание и не ждёт его завершения. Сохранённые пользователем артефакты не удаляются.
Ошибка уборки не меняет код выхода; гибель уже готового уборщика не останавливает
Goat и не разрешает удаление файлов из-под продолжающегося исполнения.

## Verification / Проверки

- CTest `integration.module_exit.*` exercises strict arguments, direct source, `.gmod`, ZIP
  `.gbin`, imported/ included files, indirect calls, callbacks, cached failures,
  catch/finally and top-level return through both runtime and public CLI paths.
- CTest `integration.process_exit.*` exercises the atomic winner, fast unbuffered
  and buffered termination, blocked output/stream locks, one common deadline,
  racing requests and unchanged codes after output failure.
- `integration.native_exit.*` covers rejected calls across the ABI boundary and
  process termination while another native worker cannot return.
- `integration.module_loading.*` retains first-call serialization, snapshot lifetime,
  late worker loading, pre-READY failure and death of an already ready cleaner.
  Real loaded DLL/SO adapters loop forever or block without cooperation; an
  explicit marker proves entry before VM exit, and cleanup is awaited separately.
- `integration.native_cleanup.*` verifies direct source and actual CLI module
  descriptor/archive execution in auto/required modes, ordinary/explicit exit,
  no deletion while the owner is alive, retained saved artifacts and interrupted
  compiler descendants. It waits for cleaner process completion or its explicit
  completion marker, not an arbitrary sleep after Goat exits.

All concurrent scenarios use explicit handshakes; external timeouts detect a
hang, not prove ordering. Deadline assertions allow scheduler delays. Existing
Linux/Windows build scripts run the suites without CTest. Local unsupported ACL
or process-inspection limitations do not weaken CI checks.

### VM-local native admission / Нативный выход из отдельной VM

An internal pre-launch host setting selects VM-local `request_exit` for both
adapter generations. The default keeps the documented process-wide behavior;
the public builtin `exit` does not change here. Each invocation records only its
first accepted code or first rejection. After the adapter unwinds to the host,
the accepted code is committed to the owning VM with no language exception or
replay. No native headers or table layouts change. Generated native propagation
and the general public exit switch are separate steps.

Внутренний параметр хоста до запуска выбирает локальный режим `request_exit`
для обоих адаптеров. По умолчанию остаётся прежнее завершение процесса ОС;
встроенный `exit` здесь не переключается. Первый принятый код или первый отказ
фиксируется в вызове. После возврата адаптера принятый код останавливает только
свою VM, без исключения языка и повторного исполнения. Раскладка таблиц ABI
не меняется; распространение остановки в генерируемом коде относится к отдельной
задаче.

### Generated native checkpoints / Точки остановки в генерируемом коде

The optional stop-poll service is appended to both ABI tables, after the
existing module import-table slot. A short table supplies no poll; its old
prefix, import offset and legacy process-wide behavior stay unchanged.
Checkpoint status means terminal stop only if the owning VM confirms it.
A confirmed stop unwinds native stack guards and the outer allocation
context, without replaying the call or manufacturing a language exception.

A generated loop checks the service immediately before the backward edge,
after the step and any post-condition. Both fallthrough and continue use
this path. Local generated calls propagate the terminal status unchanged.
A stoppable host only enters an archive whose validated loaded image exports
the immutable `goat_module_stop_poll_v1` marker with version 1. Missing or
unknown markers fall back to bytecode before adapter entry. The legacy scalar
descriptor needs its explicit poll flag. Native cross-image imports also fall
back unless their complete checkpoint capability can be established.

Необязательный сервис проверки остановки дописан в конец обеих таблиц ABI,
после прежнего слота таблицы импортов в модульном ABI. Короткая таблица
сохраняет старый префикс и поведение. Статус остановки принимается только с
подтверждением своей VM. Подтверждённый статус очищает охранные кадры и
временную память без повторного исполнения и исключения языка.

Генерируемый цикл проверяет запрос перед обратным переходом, после шага и
условия do-while. Обычное завершение тела и continue проходят через одну
точку. Локальные нативные вызовы передают статус наружу. Для прерываемого
режима хост проверяет неизменяемый маркер версии 1 в том же загруженном
образе. Старые и неизвестные варианты исполняются на VM до входа в адаптер.
Для старого скалярного ABI требуется явный флаг; межбиблиотечные импорты без
доказанного покрытия точками остановки остаются на VM.

### A native activation that returns late / Поздний возврат внешнего вызова

A stop request revokes further Goat execution, not physical execution of an
uncooperative library. The active adapter still owns its call frame, temporary
memory and argument references. In module mode the running snapshot also owns
the loaded image and the cleanup service. The stop caller can continue, but
must not report the target complete or free these resources while the native
activation is still live.

When a parked adapter returns, the host observes the selected stop before
publishing its value or backend failure. A late retry is not replayed. Host
services for new effects and exit cannot override the selected stop; existing
allocation and deallocation remain available until the adapter unwinds. Normal
teardown then unloads the module once, and the existing owner-death cleaner
removes temporary extraction files. This does not add an OS shutdown rule for
a library that never returns or change the legacy process-wide exit contract.

Запрос остановки запрещает новое исполнение Goat, но не прерывает физически
внешнюю библиотеку. Пока адаптер не вернулся, активный вызов держит свой
контекст, временную память и аргументы. Загруженный образ и уборщик принадлежат
активному снимку модуля. Тред, запросивший остановку, может продолжить работу;
завершение целевой VM нельзя объявлять, пока нативный вызов ещё использует данные.

После возврата хост проверяет принятый код остановки до публикации результата
или ошибки адаптера. Поздний запрос повтора не запускает Goat повторно. Сервисы
новых эффектов и выхода не меняют принятый результат; выделение и освобождение
памяти доступны до выхода из адаптера. Штатная очистка выгружает модуль один
раз, а существующий уборщик удаляет временную распаковку после завершения
процесса-владельца. Завершение ОС при невозвращающейся библиотеке и прежний
глобальный режим exit здесь не меняются.

### Quarantine and the last host boundary / Карантин и граница последнего хоста

An executor with an accepted stop may enter host quarantine only when every
remaining active Goat thread is inside a native call without proven cooperative
checkpoints. This status is derived from VM execution ownership, not a timeout
or a guess about whether foreign code will return. Quarantine retains the
registration, call memory, image, and cleanup ownership. It never publishes
a result, releases waiters, or attempts OS thread cancellation.

The separate host supervisor can seal the boundary only when every remaining
registration is quarantined. A runnable peer or unresolved launch reservation
blocks it. A late return before sealing restores normal teardown. If sealing
wins, the host uses the existing whole-process terminator, preserving the
original VM's retired result (including zero), or its accepted stop code when
the original VM itself is pinned. The OS reclaims the active image without
in-process unloading; the external cleaner removes extraction files after
owner death. Output-flush rules are unchanged.

После принятия stop VM попадает в карантин хоста, только когда все оставшиеся
активные треды находятся в нативных вызовах без доказанных точек остановки.
Основание — состояние выполнения под блокировкой VM, а не тайм-аут и не
попытка отличить долгий вызов от бесконечного. Регистрация, память вызова,
образ и владение уборкой остаются живы. Карантин не публикует результат, не
будит ожидание результата и не прерывает тред средствами ОС.

Отдельный наблюдатель хоста может закрыть границу только тогда, когда остались
лишь карантинные регистрации. Работающая VM и незавершённое резервирование
запуска запрещают выход. Если вызов успел вернуться до закрытия границы,
действует штатная очистка. Иначе хост использует прежнее завершение процесса
ОС с сохранённым кодом исходной VM (включая ноль) либо с её принятым stop-кодом,
если исходная VM осталась в C. Образ не выгружается под живым тредом;
временную распаковку удаляет внешний уборщик после смерти владельца.
Правила сброса вывода не меняются.
