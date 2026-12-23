# Native support library / Библиотека поддержки нативного кода

## Русский

Генерируемый C-модуль подключает `native_runtime.h`. В самом модуле остаются
специализации пользовательских функций, адаптеры и таблица метаданных.
В публичных заголовках `include/goat` находятся ABI, объявления строковых
операций и короткие обёртки. Арифметические операции и защита стека остаются
встраиваемыми; состояние защиты стека локально для потока и единицы трансляции.
Не следует разносить функции одного генерируемого модуля по разным C-файлам.

Перед входом в нативный код модуль проверяет каждый достижимый прямой вызов
по функции и типам аргументов. Если в цепочке A → B → C нет версии C для
вещественного аргумента, модуль исключает соответствующие версии B и A.
Проверка повторяется до стабилизации, в том числе при взаимной рекурсии.
Целочисленная цепочка может по-прежнему вызывать `println` через общий контекст
сервисов. Ветвь исключается только по доказательству для всей специализации.

Строковые алгоритмы реализованы в `src/native/strings.c` и отдельно собираются
в статическую библиотеку `libgoat_native.a` (цель CMake `goat_native`). Она не
содержит VM или собственного аллокатора: память и локаль обслуживаются через
таблицу сервисов интерпретатора. Библиотека собирается с PIC и без LTO, чтобы
подлинковываться к DLL/SO совместимым C-компилятором. Архив должен соответствовать
ОС, архитектуре, CRT и ABI интерпретатора. Нужный код включается в результирующую
DLL/SO; отдельная динамическая библиотека Goat при запуске не требуется.

В `include/goat/native_services.def` порядок записей задаёт порядок полей обоих ABI.
Новые сервисы добавляют в конец. Из реестра компилятор C получает типы полей,
инициализаторы и проверки обязательных указателей. Анализатор и генератор C
используют те же записи для описания сигнатур, эффектов, возможных исключений
и выбора функций моста. Наличие записи само по себе не разрешает нативный вызов.

Релизный пакет содержит `bin/goat`, заголовки и реестр в `include/goat`, а также `lib/libgoat_native.a`.
При этом готовый архив вместе с заголовками встроен и в интерпретатор. Для
автоматической компиляции (`--native`, `--save-library`) интерпретатор извлекает
их в приватный временный каталог, передаёт архив линкеру **после C-файла** и
удаляет временные файлы. Поиск библиотек в исходниках, PATH или текущей папке
не нужен; перенос одного исполняемого файла сохраняет эту возможность.

`--save-c` сохраняет рядом с C-файлом заголовки, `native_services.def` и `libgoat_native.a`.
Идентичные файлы переиспользуются; отличающиеся не перезаписываются, и экспорт
завершается ошибкой. Для новой версии используй новый каталог или явно убери
старые файлы SDK. Ручная сборка экспортированного модуля на Linux:

```sh
./target/goat --save-c program.goat
cc -std=c11 -O2 -fPIC -shared -fno-fast-math -ffp-contract=off program.c libgoat_native.a -lm -o program.so
```

`--print-c` печатает только C. При ручной сборке с установленным SDK:

```sh
cc -std=c11 -O2 -fPIC -shared -fno-fast-math -ffp-contract=off -I/path/to/package/include/goat program.c /path/to/package/lib/libgoat_native.a -lm -o program.so
```

Для MinGW используй `-shared -static -static-libgcc -DGOAT_NATIVE_BUILD`,
`-fno-fast-math -ffp-contract=off` и разрядность, совпадающую с интерпретатором.
Архив также ставится после исходника/объектных файлов, перед `-lm`.

CMake сначала собирает архив, затем `scripts/embed_native_runtime.cmake`
генерирует его встроенную копию и заголовки в
`<каталог сборки>/generated/native_runtime_data.inc`. Изменение реализации,
заголовков или генератора обновляет зависимые результаты. Ни архив, ни `.inc`
не хранятся в Git; Python для сборки не требуется.

ABI загрузчика — версии 2. Подробнее: [контекст памяти](native-memory.md),
[строковые операции](native-strings.md).

## English

Generated C includes `native_runtime.h` and contains program specializations,
adapters and metadata. Public headers contain the ABI, string declarations and
small wrappers. Numeric helpers and stack guards remain inline; guard state is
thread-local and translation-unit-local, so keep a generated module in one C file.

Before native entry, the module checks each reachable direct call by function
identity and argument types. If A → B → C lacks a real specialization of C,
the module excludes the corresponding versions of B and A. This repeats until
the set stabilizes, including for mutually recursive calls. The integer chain
can still call `println` through the shared service context. Discarding a branch
requires a proof that holds for the entire specialization.

String algorithms live in `src/native/strings.c`, built separately as
`libgoat_native.a` (CMake target `goat_native`). The library contains no VM or
allocator: memory and Unicode scalar services are dispatched to the interpreter. It is
built with PIC and without LTO for linking into native DLL/SO modules. Match the
archive's OS, architecture, CRT and ABI to the interpreter. Linked code becomes
part of the resulting module; no additional Goat DLL/SO is needed at execution.

The order of entries in `include/goat/native_services.def` fixes the field order
in both ABIs. Append new services at the end. The C compiler derives the typed
fields, host initializers and required callback checks from this registry.
Analysis and C generation share the signatures, effects, exception flags and
bridge names. A registry entry alone never authorizes native execution.

Release packages contain `bin`, `include/goat` and `lib/libgoat_native.a`.
The interpreter also embeds the matching archive and headers: automatic native
compilation stages them privately, links the archive after the generated source,
and removes the temporary SDK. No checkout or installation-path discovery is
required, even when only the interpreter executable is relocated.

`--save-c` exports the headers, `native_services.def` and the archive beside the C source. Identical
files are reused; conflicting files are preserved and cause export failure.
Use a new directory when upgrading the SDK. The commands above show Linux
manual linking of exported C and `--print-c` output with an installed package.
On MinGW use `-shared -static -static-libgcc -DGOAT_NATIVE_BUILD` and strict
floating-point options, matching the interpreter bitness. Link the archive
after source/object files and before `-lm`.

CMake builds the archive before generating the embedded bytes in
`<build directory>/generated/native_runtime_data.inc`. Implementation/header
changes trigger dependent rebuilds. Binary archives and generated `.inc` files
are not tracked in Git; the build-time generator requires CMake, not Python.
The loader uses ABI v2 with a per-call [memory context](native-memory.md).
See also [native string operations](native-strings.md).

## Арифметическое исключение / Arithmetic exception

Код 9 (`GOAT_NATIVE_DIVISION_BY_ZERO` для legacy v2,
`GOAT_MODULE_DIVISION_BY_ZERO` для модульного ABI v1) означает завершение
вызова с исключением Goat `Exceptions.DIVISION_BY_ZERO`. Адаптер возвращает
статус непосредственно, не публикует значение и не передаёт указатель на объект
VM. Вложенные нативные вызовы возвращают статус вверх без повторения действий.
Хост после восстановления execution/GC формирует исключение и стек вызовов,
освобождает память внешнего вызова. Принятая остановка VM имеет приоритет,
а ранее зафиксированная ошибка сервиса не заменяется арифметической ошибкой.
В отличие от разрешённого чистого повторного выполнения, этот статус не
разрешает повторять тело в VM, даже если тело было чистым. Неизвестный статус
по-прежнему считается ошибкой ABI. Старый хост, не знающий код 9, безопасно
прерывает вызов как ошибку нативного адаптера, а не как перехватываемое исключение;
он не повторяет тело. Для перехвата требуется новая версия интерпретатора.
Новых полей таблицы сервисов, форматов значений и дополнительных callback нет.
Модули, собранные со старыми заголовками, не меняют поведения.
Генератор C использует этот статус для доказанных числовых операндов `/`.
Оба операнда вычисляются один раз слева направо до проверки делителя. Ноль
любого знака вызывает исключение; случай `INT64_MIN / -1` насыщается до
`INT64_MAX` до вычисления остатка или частного на C. Два целых дают целый
результат при нулевом остатке, иначе вещественный; при вещественном
операнде результат всегда вещественный. Преобразование целых к binary64
округляется до деления, в том числе на x87. Доказанный узкий тип результата
использует обычный слот C, а объединённый `numeric` сохраняет фактический
тег. Недоказанные контракты, в том числе пользовательская перегрузка
оператора, остаются в VM до входа в нативное тело. Внутренний генератор
C-функции без возвращаемого статуса не поддерживает потенциально
исключительное деление.

Status 9 (`GOAT_NATIVE_DIVISION_BY_ZERO` in legacy v2 and
`GOAT_MODULE_DIVISION_BY_ZERO` in module ABI v1) completes the invocation
with Goat's `Exceptions.DIVISION_BY_ZERO`. The adapter returns the status
directly without publishing a result or referring to VM objects. Nested native
calls propagate the status without repeating effects. Once execution and GC
participation are restored, the host builds the exception and trace and releases
the outer invocation's memory. An accepted VM stop takes precedence; an already
recorded service error cannot be replaced by the arithmetic error. Unlike a
permitted pure retry, this status never authorizes replay in the VM, even for a
pure body. An unknown status remains an ABI failure. An older host that does not
recognize 9 terminates the invocation as a native adapter failure rather than
a catchable exception; it does not replay the body. Catching the exception
requires an updated interpreter. No service fields, value layouts or callbacks
are added, and modules built against older headers retain their behavior.
The C generator uses this status for proven numeric operands of `/`. Both
operands are evaluated once from left to right before checking the divisor.
Zero of either sign raises the exception; `INT64_MIN / -1` saturates to
`INT64_MAX` before evaluating either C remainder or quotient. Two integer
operands yield an integer when the remainder is zero, otherwise a real;
a real operand always yields a real. Integer-to-binary64 conversions are
rounded before dividing, including on x87. A proven narrow result can use a
plain C slot, while a joined `numeric` preserves the actual tag. Unproven
contracts, including user-defined operator dispatch, remain in the VM before
native entry. The internal status-less C function generator does not support
potentially exceptional division.
