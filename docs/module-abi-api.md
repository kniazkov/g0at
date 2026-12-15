# ABI модулей / Module calling ABI

## Русский

`include/goat/module_abi.h` определяет контракт `goat.adapter.v2`. Каждая
специализация экспортирует `goat_fn_<specializationId>_v2` с C linkage
и `__cdecl` на Windows/x86. Адаптер получает контекст, номер ABI (2), число
аргументов, массив значений и указатель на результат. Он возвращает статус.
Структуры значений, строк, сервисов и контекста сохраняют раскладку v1.
Длина строки имеет тип uint64. Размер значения и строкового представления
равен 16 байтам, выравнивание — 8 байт, включая MINGW32.

Загрузчик исключает ABI 1 до извлечения библиотеки. Проверка метаданных
`goat_module_descriptor_read_metadata` позволяет сравнивать старые описания
с архивом без загрузки кода. Для нативного запуска пересобери модуль.

`src/module/module_abi.h` предоставляет:

- `goat_module_descriptor_read`: ограниченный снимок `GOATND01`, длина uint64 LE,
  строгий канонический `native.schema.json` и завершающий ноль вне длины. Нет
  strlen, указателей внутри описания и загрузки DLL/SO. Переполнение, обрезание,
  лишние байты, неизвестная схема/ABI и неканоническое представление отвергаются.
- `goat_module_abi_validate`: проверка точной версии интерфейса и специализаций
  уже проверенного схемой варианта. Символ точно соответствует specializationId;
  идентификаторы уникальны внутри варианта. Для одной functionId пересекающиеся
  условия отвергаются. Разные модули проверяются отдельно, числовой ID не создаёт
  глобальной привязки. Связи с FUNC/байткодом проверяет [этап #233](module-consistency-api.md).
- `goat_module_value_valid`: проверка tag/reserved/payload, нулей в padding,
  Unicode scalars и размеров строк. Перед разыменованием строк вызывается
  предоставленная хостом проверка читаемого диапазона. Этот callback не является
  пользовательским кодом языка. Память остаётся стабильной до копирования результата.
- `goat_module_abi_invoke`: один вызов адаптера после проверки контекста и аргументов.
  Адаптер получает временный обнулённый буфер. Хост записывает результат в буфер
  вызывающего только после проверки статуса, типа и представления.
  Ненулевой статус возвращается хосту как ошибка вызова. Только PURE_RETRY
  допускает отдельно проверяемый чистый повтор, описанный ниже. При ошибке прежнее
  значение сохраняется. Хост копирует заимствованные строки до освобождения аргументов/контекста. Буферы результата и
  аргументов должны быть отдельными. Хостовые таблицы и массив аргументов являются
  доверенными доступными объектами; размеры этих объектов обеспечивает вызывающий.

`module_guards.h` проверяет декларативные условия без исполнения Goat-кода,
перегрузок, callback и обращений к свойствам. Отсутствующий фактический аргумент
считается null; лишние уже вычисленные аргументы не добавляют формальных слотов.
Типы точные, без преобразований. Строки сравниваются целиком с явной длиной,
включая нули; ±0 равны, NaN следует IEEE. Проверка пересечений использует свидетелей
по всем скалярным доменам: границы и соседние представимые значения, отдельный NaN,
null/boolean и строковые равенства/исключения. Невыполнимые условия допустимы, но
никогда не выбираются, как в эталоне формата. При отсутствии совпадения функция
проверки возвращает false, не вызывает ни native, ни VM.

Новый ABI не даёт доступ к VM-объектам. Услуги памяти выполняются хостом с тем же
opaque state; только внешний владелец делает bulk cleanup. Unicode-услуги используют
17.0.0; полное изменение регистра не сводится к циклу простых scalar callbacks.
Exit не является самостоятельным C exit: общий механизм завершения реализован
в #207/#230 ([API](module-exit-api.md)). Неподдержанные операции не становятся
нативными только из-за наличия подходящей скалярной сигнатуры.

В #230 к таблице сервисов добавлен необязательный хвост `request_exit`; прежний
обязательный размер `GOAT_MODULE_SERVICES_SIZE` заканчивается на `to_lower` и не
меняется. Перед обращением к хвосту проверяются `GOAT_MODULE_EXIT_SERVICES_SIZE`
и указатель callback; старые провайдеры без хвоста допустимы. Допустимый exit
не возвращается. Отказ проверок аргументов/контекста возвращает
`GOAT_MODULE_HOST_EXCEPTION` (6), который адаптер немедленно передаёт наружу.
Только при наличии действительно сохранённого исключения хоста runtime
превращает этот статус в обычное исключение Goat; поддельный статус, игнорирование
отказа или продолжение с успешным статусом остаются нарушением ABI. Повтора на VM
нет. Legacy native v2 получает такой же необязательный хвост с собственными
именами типов, `GOAT_NATIVE_EXIT_SERVICES_SIZE` и `GOAT_NATIVE_HOST_EXCEPTION`;
приведение разных ABI друг к другу по-прежнему запрещено. Формат значений,
номер модульного ABI и встроенное описание не меняются.

### Границы и проверки

Читатель описания принимает **уже безопасно скопированный** буфер. Это не проверка
произвольного адреса из OS loader: принадлежность всех mapped ranges загруженной
библиотеке проверяет загрузчик #210 до копирования. Сравнение встроенного описания
с выбранной записью архива выполняет #233. Runtime-выбор всех применимых
специализаций, защита от неоднозначности при вызове, преобразование VM-аргументов,
сохранение/потеря привязки clone/flat реализованы в [#232](module-dispatch-api.md).

`ctest --test-dir build/<config> --output-on-failure -R '^integration.module_abi$'` проверяет
описания, повреждённые значения, границы условий и реальную библиотеку с экспортом
описания и адаптера. Вызов проходит через новый ABI, а не старый query ABI или VM
fallback. Существующая матрица Linux GCC/Clang x86-64/ARM64 и Windows
MINGW32/MINGW64/UCRT64 запускает тот же набор. Сборка тестовой библиотеки не требует
готовой интеграции .gmod (#211); полноценная поставка модуля проверяется в #219.

## English

`include/goat/module_abi.h` defines `goat.adapter.v2`. Export each specialization
as `goat_fn_<specializationId>_v2` with C linkage and Windows/x86 `__cdecl`.
The adapter takes the context, ABI version (2), argument count, value array
and result pointer. It returns a status. Values, strings, services and contexts
retain their v1 layouts. String lengths are uint64. Values and string views
occupy 16 bytes with 8-byte alignment, including on MINGW32.

The loader rejects ABI 1 before extraction. Offline tools can compare an old
descriptor with the archive through `goat_module_descriptor_read_metadata`
without loading code. Rebuild the module to run its native functions.

`src/module/module_abi.h` provides bounded canonical `GOATND01` snapshot parsing,
strict native JSON schema support, exact ABI/symbol validation and checked one-shot
calls. Truncation, overflow, trailing bytes, a missing terminal zero, unsupported
versions and noncanonical JSON are errors. Specialization IDs are unique within
a variant; overlapping guards for one function are rejected. IDs remain local
to each independently validated module, not a global binding key. #233 now checks links to FUNC/bytecode and comparison with the archive's
selected descriptor; see [consistency API](module-consistency-api.md).

Value checks cover tags, reserved fields, padding, canonical payloads, Unicode
scalars and overflow-safe explicit string lengths. A host readable-range callback
is required before dereferencing string pointers; this is not a Goat callback.
The memory must remain stable through validation and consumption. Trusted host
service tables and argument arrays must be accessible objects of the stated size;
output and argument buffers must be separate. The host controls their lifetime.

The host passes a zeroed temporary to the adapter and publishes its value only
after checking the status, expected type and representation. Every nonzero or
unknown status after entry signals failure. The caller's buffer remains unchanged.
The VM must never replay observable effects after a failed call.
Strings are borrowed and copied before outer-call cleanup. Allocation uses host
services and the same opaque state; only the outer owner performs bulk cleanup.
Unicode services use 17.0.0; full string case mapping needs the pinned algorithm,
not just a loop of simple scalar callbacks. Exit uses the common Goat mechanism
in #207/#230, not independent C termination. Unsupported operations do not become
native merely because their signatures contain scalar types.

#230 appends an optional `request_exit` service tail. The mandatory
`GOAT_MODULE_SERVICES_SIZE` prefix still ends at `to_lower`; existing providers
remain valid. Check `GOAT_MODULE_EXIT_SERVICES_SIZE` and the callback before use.
Valid exit never returns. Rejected argument/context checks return
`GOAT_MODULE_HOST_EXCEPTION` (6), which the adapter must propagate immediately.
Only an actual pending host exception permits the runtime to interpret this
status as a Goat exception. A forged status or an adapter ignoring the rejected
request remains an ABI violation. No VM replay occurs. Legacy native v2 has an
equivalent optional tail with its own types, `GOAT_NATIVE_EXIT_SERVICES_SIZE` and
`GOAT_NATIVE_HOST_EXCEPTION`; the two ABIs must not be reinterpreted. Value wire
layouts, module ABI version and embedded descriptors are unchanged.

`module_guards.h` performs no user code, overload, callback or property access.
It uses exact types; missing arguments are null and extra already-evaluated
arguments add no formal slots. String comparison includes embedded zeros. Signed
zeros compare equal and NaNs follow IEEE. Overlap is decided using witnesses in
all scalar domains: endpoints/neighbors, NaN, finite null/boolean domains and
string equality/exclusion. Unsatisfiable guards remain valid but never match,
as in the reference format. A mismatch returns false without invoking VM/native.

The descriptor parser accepts an **already safely copied snapshot**. It is not a
probe of arbitrary OS memory: #210 verifies mapped ranges belong to the loaded
library before copying. #233 compares embedded and archive metadata. Runtime
ambiguity checks, VM argument conversion and clone/flat binding retention are
implemented in [#232](module-dispatch-api.md). The legacy runtime remains separate.

Run `ctest --test-dir build/<config> --output-on-failure -R '^integration.module_abi$'` for
malformed envelopes/values, guard boundaries and a real shared library exporting
the descriptor and fixed adapter. Actual calls use the new ABI, not VM fallback
or the legacy query ABI. Every existing Linux GCC/Clang x86-64/ARM64 and Windows
MINGW32/MINGW64/UCRT64 job runs these tests. Controlled library compilation does
not wait for .gmod integration #211; the complete packaged pipeline remains #219.

## Безопасный повтор чистой функции

`GOAT_MODULE_PURE_RETRY` (7) сообщает об исчерпании ресурсов доказанно чистого
тела. Генератор выдаёт этот статус только для специализации без эффектов. Хост
дополнительно проверяет подходящее к фактическим типам аргументов доказательство
`effects.may=[]`, `effects.unknown=false` в метаданных функции. Более узкие
ограничения значений и диапазонов пока не используются для разрешения повтора.
Обычный `GOAT_MODULE_RESOURCE_LIMIT` (4) остаётся окончательной ошибкой.

Повтор использует уже вычисленные аргументы; нативные вызовы внутри повторяемого
тела и его потомков отключены. Сохранённое исключение сервиса хоста, запрос exit
и нарушение ABI не разрешают повтор. Нативный код обязан честно соблюдать этот
контракт; метаданные и статусы не являются защитой от вредоносной библиотеки.

## Safe pure-resource retry

`GOAT_MODULE_PURE_RETRY` (7) is reserved for resource exhaustion in a proven pure
body. Generated wrappers emit it only for an effect-free specialization. The host
also requires a metadata summary covering the actual argument types with
`effects.may=[]` and `effects.unknown=false`; narrower value/range predicates are
conservatively excluded. Ordinary `GOAT_MODULE_RESOURCE_LIMIT` (4) is terminal.
The VM reuses evaluated arguments and disables native dispatch throughout the
retried call subtree. Host exceptions, exit requests and ABI violations never
permit replay. This is a trusted native-code contract, not a security boundary.
