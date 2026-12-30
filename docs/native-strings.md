# Native string declarations / Объявления нативных строк

## Русский

Публичный `goat/native_abi.h` объявляет два типа:

| Тип | Поля | Назначение |
| --- | --- | --- |
| `goat_native_string_view_v2_t` | `const gchar_t *data`, `size_t length` | Неизменяемое представление чужой памяти, в том числе подстроки |
| `goat_native_string_buffer_v2_t` | `gchar_t *data`, `size_t length`, `size_t capacity` | Изменяемый буфер, выделенный через контекст нативного вызова |

Длина и вместимость измеряются в Unicode-скалярах `gchar_t` (C11 `char32_t`,
ровно четыре байта), а не в байтах или видимых графемах. Символ вне BMP занимает
один элемент на Windows и Linux. Нормализация не выполняется. Это внутрипроцессные
структуры; остальные части переносимого ABI реализуются отдельно.

Представление не требует завершающего нуля и никогда не освобождает память.
`{NULL, 0}` — допустимая пустая строка. При ненулевой длине указатель обязан
давать доступ к указанному числу единиц. Встроенные нули допустимы: длину
нельзя вычислять через `wcslen`.

Буфер `{NULL, 0, 0}` не требует выделения памяти. Непустое выделение содержит
`capacity + 1` единиц, `length <= capacity`, `data[length] == 0`. Перед
выделением необходимо проверить переполнение сложения и умножения на
`sizeof(gchar_t)`. Вместимость не включает завершающий ноль. Даже пустой
буфер может сохранять выделенную память.

Память выделяется только через `goat_native_allocate` и освобождается через
тот же [контекст](native-memory.md). Индивидуально освобождать можно только
исходный указатель выделения, не подстроку; после освобождения поля буфера
обнуляются. Копирование структуры не создаёт второго владельца. Замена или
освобождение памяти инвалидирует представления на неё. Буфер и его
представления не переживают внешний нативный вызов; интерпретатор обязан
скопировать результат до общей очистки контекста.

Операции объявлены в `goat/native_strings.h`, который также подключается из
`native_runtime.h`. Реализации находятся в `src/native/strings.c` и собираются
в `libgoat_native.a`; [правила линковки](native-runtime.md). Все функции имеют префикс
`goat_native_string_`:

| API | Метод языка |
| --- | --- |
| `length`, `is_empty`, `is_blank` | `length`, `isEmpty()`, `isBlank()` |
| `char_at`, `substring`, `trim` | `charAt(i)`, `substring(begin, end)`, `trim()` |
| `contains`, `index_of`, `last_index_of` | `contains(s)`, `indexOf(s)`, `lastIndexOf(s)` |
| `starts_with`, `ends_with` | `startsWith(s)`, `endsWith(s)` |
| `to_upper_case`, `to_lower_case` | `toUpperCase()`, `toLowerCase()` |
| `replace`, `repeat`, `format` | `replace(old, new)`, `repeat(n)`, `format(...)` |
| `concat` | конкатенация `+` |
| `copy`, `view`, `release` | вспомогательные операции владения |

Методы, создающие строку, принимают контекст и указатель на **пустой выходной
буфер**, возвращают статус `GOAT_NATIVE_OK`, `GOAT_NATIVE_BAD_REQUEST` или
`GOAT_NATIVE_ABI_MISMATCH`. При ошибке выходной параметр не меняется. Результат
всегда независим от входной памяти; после использования его можно освободить
через `release` или оставить общей очистке. Нельзя передавать непустой выходной
буфер или совмещать его с входом. `char_at` возвращает статус и пишет код в
`uint32_t *`; отрицательный индекс или индекс за границей — ошибка. Для
`substring(begin)` передай длину как `end`. `is_blank` также возвращает статус
и пишет результат в `bool *`. Остальные предикаты и поиск возвращают значение
напрямую; поиск несуществующей подстроки возвращает `-1`.

Входные представления должны удовлетворять контракту и иметь длину не больше
`GOAT_NATIVE_STRING_MAX`. Библиотека проверяет арифметику размера результата;
отрицательные повторы и непредставимый размер возвращают `BAD_REQUEST`.
Реальное исчерпание памяти остаётся фатальным в аллокаторе интерпретатора.
Ни `malloc`, ни `free`, ни скрытых глобальных буферов в нативной библиотеке нет.

`format` принимает массив **уже преобразованных в строки** аргументов.
`%0`, `%1` и т. д. подставляются без повторного разбора подставленного текста;
отсутствующие и переполненные номера остаются как есть. Символьные аргументы
поиска, замены и конкатенации также передаются как строковые представления.
Преобразование произвольных объектов языка — обязанность вызывающего адаптера.

`trim` и `is_blank` используют Unicode White_Space, отдельные символы — простые
отображения регистра, строки — полные отображения с расширениями и контекстом.
Все таблицы зафиксированы на Unicode 17.0.0; локаль и CRT не влияют на результат.
Проверка префикса таблицы сервисов сохраняется. Старые native-модули требуют пересборки.

## Сквозной нативный вызов

`GOAT_NATIVE_STRING` в `goat_native_value_v2_t` содержит указатель на
`goat_native_string_view_v2_t`. Размер и выравнивание прежнего числового
значения ABI v2 сохраняются. Старые загрузчики не принимают новый тег;
числовые модули совместимы. Входной дескриптор принадлежит контексту вызова,
его данные заимствуются у живого объекта Goat. Нативная функция получает и
возвращает представление по значению. Адаптер размещает дескриптор результата
в контексте; интерпретатор копирует данные в строковый объект **до** общей
очистки и освобождения аргументов. Возврат исходного аргумента безопасен,
включая пустые строки и встроенные нули.

Простой пример `example/native_string_identity.goat` (в релизном пакете —
`examples/native_string_identity.goat`):

```sh
./target/goat --native required --save-native identity.report example/native_string_identity.goat
```

Чистая `identity(value) { return value; }` выполняется нативно. Тест требует
`preparation=ready`, `bound=1`, `attempts=1`, `succeeded=1`, `retries=0`,
а также проверяет время жизни результата, вложенный нативный вызов и запуск
сохранённой `.gbin`/DLL/SO пары без исходника и компилятора. Адаптер проверяет
тег, дескриптор, размер и отсутствие NULL-данных при ненулевой длине.

В `example/native_string_concat.goat` чистая функция принимает две строки и
возвращает `left + right`; `println` вызывается уже после возврата в VM.
Генератор вызывает `goat_native_string_concat` из статической библиотеки,
вычисляя операнды слева направо. Буфер выделяется через контекст интерпретатора,
результат копируется в Goat до очистки контекста. Поддерживаются цепочки
конкатенаций и вложенные нативные вызовы. Если справа число, логическое значение
или символ, генератор вызывает нативный `str` из статической библиотеки.
Явные вызовы `str` (в том числе через неизменяемый псевдоним) используют те же
реализации. Преобразование строки возвращает её представление без копирования.
Форматирование вещественных чисел использует общий с VM исходный код.
Строковые литералы сохраняются как статические массивы кодовых единиц `gchar_t`.
Типы, ещё не представимые в нативном коде (например объекты), остаются в VM.

Пример `example/native_quadratic.goat` принимает три вещественных коэффициента
(`a != 0`), нативно вычисляет корни и возвращает русскоязычную строку.
Печать выполняется после возврата в VM. Обратный коэффициент вычисляется через
`pow(a, -1.0)`: оператор деления пока не входит в поддерживаемый генератором набор.
Тесты проверяют три случая дискриминанта, цепочки преобразований, порядок вычисления,
пустые строки, Unicode и встроенные нули, а также повторные и сохранённые вызовы.

```sh
./target/goat --native required --save-native concat.report example/native_string_concat.goat
```

Генератор C связывает все перечисленные строковые методы с библиотекой: `isEmpty`,
`isBlank`, `charAt`, `substring`, `contains`, `indexOf`, `lastIndexOf`, `startsWith`,
`endsWith`, `trim`, `toUpperCase`, `toLowerCase`, `repeat`, `replace`, `format`.
Поддерживаются `s.method(...)`, обычные вызовы `method(s, ...)`, неизменяемые
псевдонимы встроенных функций и свойство `s.length`. Тип получателя должен быть
доказан как строковый; одноимённые методы других объектов не подменяются.
Получатель метода вычисляется и сохраняется перед аргументами, как в VM; лишние
аргументы также вычисляются слева направо.
`format` использует нативный `str` для целых, вещественных, булевых значений и символов.
Ошибки индекса или размера возвращают управление VM для штатного исключения;
временная память освобождается контекстом вызова.

Внешний ABI принимает и возвращает целые, вещественные, строки, булевы значения
и символы. Предикаты и `charAt` могут возвращать результат прямо в VM без `str`;
подробнее о представлении значений — [нативные скалярные типы](native-scalars.md).
Тесты `string_methods` и `string_method_errors` входят в общий нативный список и
сравнивают исходный и сохранённый нативный запуск с VM.

## English

`goat/native_abi.h` declares an immutable borrowed `goat_native_string_view_v2_t`
(data, length) and a mutable context-owned `goat_native_string_buffer_v2_t`
(data, length, capacity). Length and capacity count Unicode scalars stored as
four-byte C11 char32_t on every supported OS. No normalization occurs. These are
in-process declarations; the remaining portable ABI layout is a separate step.

A view needs no terminator, permits embedded zeros, and never releases storage.
NULL data is permitted only for zero length. A buffer starts as `{NULL, 0, 0}`;
allocated storage contains capacity + 1 units, length <= capacity, and a zero
at data[length]. Check addition and multiplication overflow before allocation.
Capacity excludes the terminator; length is authoritative even with embedded zeros.

Allocate and release through the same native memory context. Only the original
allocation pointer may be released; reset the buffer afterwards. Copying the
struct does not duplicate ownership. Replacing/releasing storage invalidates
borrowed views. Neither type extends storage lifetime beyond the outer call;
the host must consume/copy results before bulk cleanup.

`goat/native_strings.h` declares all string methods listed above plus concatenation,
and is included by `native_runtime.h`. Implementations are compiled separately from
`src/native/strings.c` into `libgoat_native.a`; see [linking instructions](native-runtime.md). Producers take a context and an **empty** output
buffer, return an ABI status, and leave output unchanged on failure. Outputs own fresh
context storage; release them explicitly or leave them to outer-call cleanup. Inputs
must be valid views no longer than `GOAT_NATIVE_STRING_MAX`; input/output aliasing is
not supported. Result-size arithmetic is checked before allocation. Negative repeats
and unrepresentable sizes return BAD_REQUEST; actual allocation failure is host-fatal.
There are no module-owned heap allocations or mutable global buffers.

`char_at` writes a uint32_t code unit with bounds checking; `substring` requires both
indices (use length for an omitted end). `is_blank` writes a bool and returns status.
Other predicates/searches return values directly, with -1 for a missing substring.
`format` takes already stringified argument views, substitutes decimal %indices once,
and preserves missing/overflowing placeholders. Character arguments to searches and
replacement likewise use converted views; VM object conversion belongs to the caller.

Classification and casing use pinned Unicode 17.0.0 tables, independently of
CRT and locale. Full string mappings may expand and apply context rules; scalar
callbacks use simple one-to-one mappings. Service-prefix checks remain in place.
Previously compiled native modules must be rebuilt.

`GOAT_NATIVE_STRING` now transports a pointer to a borrowed string view without
changing the numeric ABI v2 value size/alignment. Older hosts reject the new tag;
old modules must be rebuilt. The generated pure identity function takes and
returns a view by value; its adapter allocates a result descriptor in the context.
The host copies the result into a Goat string before context cleanup and argument
release, making aliased results safe. Bounds/descriptor checks precede native entry.

Run the example above with `--native required`. Tests require exact successful-call
counts with no retries, cover Unicode/NUL/empty strings, argument/result lifetimes,
nested native calls and saved programs without source or compiler.
`example/native_string_concat.goat` adds two string parameters inside a pure native
function, then prints the returned result in the VM. Generated code calls the linked
`goat_native_string_concat` implementation, evaluates operands left to right, and
allocates through the host context. Tests also cover chained concatenation and
context-owned result lifetime. A non-string right operand (integer, real, boolean or
character) is converted by the native str implementation, also used for explicit
str calls and immutable aliases. Real formatting shares its source with the VM.
String literals use static gchar_t arrays. Objects and other values without a native
representation remain in the VM.

All string methods listed above now lower to the linked runtime, both as direct
`s.method(...)` calls and as builtin `method(s, ...)` calls (including immutable
aliases). The `s.length` property is also supported. Method resolution requires a
proven immutable string receiver. The receiver is evaluated and retained before
explicit arguments, including ignored extra arguments, matching CALLM. Invalid indices/sizes trigger
VM retry with ordinary language exceptions and invocation-context cleanup.
The external ABI carries integer, real, string, boolean and character values.
Predicates and `charAt` return their native types directly to the VM; see
[native scalar types](native-scalars.md).
The shared native suite covers every method, chaining, argument order, embedded
zeros, character operands, formatting, shadowing, invalid arguments and saved modules.

`example/native_quadratic.goat` takes three real coefficients with a nonzero leading
coefficient, computes roots natively and returns a string printed by the VM. It uses
`pow(a, -1.0)` for the reciprocal because division is not yet lowered. Tests compare
all discriminant cases, chained conversions, evaluation order and saved execution.

The differential test builds an independent shared module, invokes it through host
callbacks, compares all methods with unoptimized VM execution, and checks empty/embedded
zero strings, Unicode, bounds, overflow, missing services and memory cleanup.


## Portable strings (#250)

`gchar_t` is C11 `char32_t`, exactly four bytes. Native views count Unicode
scalars; supplementary characters occupy one element, and embedded zeros are
content. Full case conversion uses the bundled Unicode 17.0.0 tables, including
expansions and Final_Sigma, shared with compiler folding and the VM. Scalar case
callbacks remain simple one-to-one mappings. No casing/classification uses the
host locale. Public headers now include `unicode.h`; saved native modules must
be rebuilt (the transitional native API's numeric ABI version restarts at 1).
The historical `_v2` C symbol names remain until the dedicated ABI work.

## Материализация с владельцем / Owner-aware materialization (#1299)

Старые функции `goat_native_string_*` и `goat_native_str_*`
по-прежнему возвращают raw-буфер, используемый внешними клиентами SDK.
Новые `goat_native_owned_string_*` и `goat_native_owned_str_*`
возвращают внутренний `native_string_t`. Те же алгоритмы копирования,
конкатенации, Unicode case mapping, repeat, replace, format и преобразования
примитивов пишут непосредственно в выбранный вид памяти: у непустого
материализованного результата ровно одно выделение, включая заголовок
совместного блока и завершающий ноль. Промежуточного raw-буфера нет.
При ошибке выходная ячейка не изменяется; входные данные заимствуются, а
не освобождаются.

Подстрока и trim могут возвращать срез. Непустой срез разделяемого
блока приобретает одну ссылку на исходного владельца и не выделяет
новую память. Его длина явная, завершающий ноль не гарантирован.
Если владельца нет, данные копируются, кроме явно доказанного статического
срока жизни. Пустой результат представлен строкой без владельца. Отсутствие
строки (null) остаётся отдельным nullable значением; неактивное поле
не передаётся producer. Результат освобождается через
`goat_native_string_drop`; он не является raw-буфером.

Это изменение библиотеки. Внешние legacy/module ABI, теги, public view и
обычное генерирование C не меняются; переход самого генератора на
owner-aware представление относится к #1300.

The old `goat_native_string_*` and `goat_native_str_*` functions still
produce raw buffers for existing SDK consumers. The additive
`goat_native_owned_string_*` and `goat_native_owned_str_*` functions
produce an internal `native_string_t`. The same copying, concatenation,
Unicode case mapping, repeat, replace, format and primitive formatting
algorithms write directly into the selected storage. A nonempty materialized
result needs exactly one allocation, including the shared header and trailing
zero; there is no intermediate raw buffer. On failure the output cell is
unchanged and input values remain borrowed.

Substring and trim can return slices. A nonempty slice of a shared payload
acquires a reference to the original owner without allocation. Its explicit
length matters: it need not be zero-terminated. Ownerless data is copied,
unless its static lifetime is explicitly proved. Empty results have no owner.
A null value remains separate from a present empty string; no producer reads
an inactive nullable payload. Release a result with
`goat_native_string_drop`, not raw-buffer release.

This is a library change. External legacy/module ABIs, tags, public string
views and ordinary C lowering remain unchanged; the migration of the
generator itself belongs to #1300.

## Внутреннее строковое представление / Internal string representation (#1300)

Теперь типизированные C-функции, временные значения, локальные переменные,
условные выражения и активное поле nullable используют `native_string_t`.
Литералы имеют статическое хранилище без владельца; входные внешние view
заимствуют данные до конца внешнего вызова. Материализующие операции вызывают
owner-aware producers, подстрока сохраняет исходного владельца, а непустой
ownerless срез копируется, если статический срок жизни не доказан непосредственно
выбранным литералом. Наличие владельца не угадывается по значению или адресу.

При вложенном вызове типизированный аргумент передаётся с исходным owner.
Отдельный скрытый вектор ABI-значений содержит заимствованные view. Наружный
адаптер проверяет статус до чтения результата и преобразует строку обратно
в прежний ABI-view. Старый helper `g_nullable_string(view)` остаётся совместим,
а `g_nullable_owned_string` сохраняет owner. Извлечение доказанного активного
nullable-поля передаёт весь дескриптор, а не заново конструирует view.

Это переход представления, а не внедрение локального refcount cleanup.
Копии дескриптора пока являются псевдонимами внутри внешнего контекста;
никакого раннего release нет. Все блоки удерживаются до единой очистки
внешнего вызова после потребления результата хостом. Actual transfer и
локальная очистка на обычном и исключительном выходах относятся к #1295.
Внешний формат, теги, ABI и условия допуска в native не изменены.

Typed C functions, temporaries, locals, conditionals and active nullable
payloads now use `native_string_t`. Literals have static ownerless backing;
external views borrow data until the outer invocation ends. Materialized
results use the owner-aware producers. A slice preserves its original owner;
a nonempty ownerless slice copies unless the selected literal emitter
directly proves static storage. Ownership is never fabricated from a value
or an address.

A nested call passes the typed descriptor with its owner intact; its separate
hidden ABI argument vector borrows views. The external adapter checks status
before reading output and converts to the unchanged ABI view. The old
`g_nullable_string(view)` helper remains compatible; the new
`g_nullable_owned_string` preserves the owner. A proven active nullable
read returns the entire descriptor rather than reconstructing a view.

This is the representation migration, not local reference-count cleanup.
Descriptor copies are still aliases within the outer native context. No
early release is emitted; the outer invocation retains all blocks and
reclaims them once the host consumes the result. Actual ownership transfer
and local cleanup on success or failure are #1295. External wire formats,
tags, ABI and native admission remain unchanged.

Проверка этой границы использует реальный сгенерированный C и исходные адреса
блоков в allocator host: один разделяемый блок для concat, общий владелец
среза, без освобождения при передаче descriptor alias. Обычный ABI-тест
проверяет всю внешнюю цепочку. Дополнительный Linux ASan/UBSan/LSan прогон
проверяет типизированные тела без установки физического stack-distance
guard: fake stack ASan разносит адреса кадров, что вызывает ложный
RESOURCE_LIMIT уже на старом неизменённом адаптере. Полные обычные,
UBSan и x87 проверки адаптеров остаются включены.

The regression uses actual emitted C and original host allocation addresses:
one shared concat allocation, the same owner for the slice, and no release
while descriptor aliases are live. The regular ABI test covers the entire
external adapter call. An additional Linux ASan/UBSan/LSan test covers typed
bodies without installing the physical stack-distance guard: ASan's fake
stack separates frame addresses, yielding a false RESOURCE_LIMIT even in the
old unchanged adapter. Full regular, UBSan and x87 adapter gates remain active.

## Владение результатом внутреннего вызова / Owned internal call result (#1311)

Успешный результат типизированной функции с контекстом содержит ровно одну
переданную ссылку при `owner != NULL`. Генератор различает временные
владельческие результаты producers/внутренних вызовов и заимствованные
псевдонимы. Новый результат перемещается в незанятую выходную ячейку без
повторного retain, исходный временный дескриптор очищается. Возврат
заимствованного shared значения приобретает ссылку до публикации результата;
условное выражение выполняет это только для выбранной ветви. Nullable
передаёт активное поле только при присутствии; на ошибке не читает и не
публикует выходную ячейку.

Ownerless непустая строка внутри сгенерированного вызова имеет доказанный
срок жизни до конца внешнего вызова: литерал либо view входных данных хоста,
которые хост удерживает до потребления результата. Все динамические
материализации используют shared storage. Это не объявление чужого view
статическим. Для произвольного внешнего ownerless дескриптора без такого
доказательства используется библиотечный acquire с копированием.

Ошибка acquire/move не передаёт владение; retain overflow на границе
возврата является терминальным BAD_REQUEST, а не поводом повторно запустить
функцию через VM. Внешний адаптер по-прежнему проверяет status и передаёт
старый view, сохраняя backing owner во внешнем контексте до потребления
хостом. Пока оставшиеся ссылки локальных псевдонимов и временных
результатов освобождаются единой outer arena cleanup, а не по выходу
из внутренней функции. Frame cleanup (#1312) и лексические пути (#1313)
будут реализованы отдельно; правила допуска C и внешние ABI не меняются.

A successful context-bearing typed function transfers exactly one owned
reference when `owner != NULL`. The emitter distinguishes owning
producer/internal-call temporaries from borrowed aliases. It moves a fresh
result into a distinct unowned output without retaining it again and clears
the source temporary. Returning a borrowed shared value acquires one
reference before publication. A conditional performs this only in its
selected branch; a nullable transfers only the present arm. Failure never
publishes or reads an output cell.

A nonempty ownerless value in generated calls has a proved outer-invocation
lifetime: a static literal or an input view whose host keeps it alive
until the result is consumed. Dynamic materialization uses shared memory.
This is not a claim that a foreign view is static. Arbitrary ownerless
storage without that proof uses the library's copying acquire.

Failed acquire/move does not transfer ownership. Retain overflow at this
boundary becomes terminal BAD_REQUEST, not a VM replay request. The
external adapter still checks status, publishes the old view and leaves
the backing owner to the outer context until the host has consumed it.
Remaining local aliases and temporary references are still reclaimed
by the single outer arena cleanup, not yet by inner exits. Frame cleanup
(#1312) and lexical/control-flow release (#1313) follow separately. Native
admission and external ABIs are unchanged.


## Владение ациклическим кадром / Acyclic owned frame (#1316)

В типизированных C функциях без повторно исполняемых участков все
владельческие слоты строк и nullable-строк объявляются в начале кадра и
инициализируются нулём. Слот локальной переменной получает acquired или
moved ссылку. Захват операнда до вычисления следующего аргумента удерживает
собственную ссылку, поэтому изменение псевдонима не инвалидирует ранее
захваченный receiver. Формальный параметр изначально заимствован, без
retain; только присваивания получают отдельный собственный слот. Замена
приобретает новую ссылку до освобождения старой, включая self-assignment.

Все результаты producers, выбранные ветви условного выражения и результаты
внутренних вызовов принадлежат кадру, пока не переданы. Нормальный возврат,
null и ошибки сходятся в единый cleanup: каждый ещё занятый слот
освобождается ровно один раз, входной guard балансируется, результат
публикуется только после успешной очистки. Ошибка сохраняет исходный
терминальный статус, исключение и стек вызовов; ошибка инварианта очистки
не превращается в VM replay. Выходной дескриптор внешнего адаптера и срок
жизни его owner до потребления хостом прежние.

Дополнительные слоты входят в существующую границу 128. Если её не удаётся
соблюсти, сохраняется прежняя генерация с outer arena, как и для функций
с циклами; это не новый отказ допуска. Переиспользование слотов на обратных
рёбрах реализуется в #1317, а более раннее лексическое освобождение в #1313.

In typed C functions without repeated sites, every owning string and
nullable-string slot is hoisted to the function entry and zero-initialized.
Local storage acquires or moves one reference. Capturing an operand pins
it before evaluating later arguments, so assignment through an alias
cannot invalidate the captured receiver. A formal starts borrowed, with
no retain; only assignments use a separate owning cell. Replacement
acquires the new reference before dropping the old, even in self-assignment.

Producer, selected conditional and nested call results remain owned by
the frame until transferred. Normal, null and failed returns converge
on one epilogue: every remaining owned slot is released exactly once,
the entry guard is balanced, and the result is published only after
successful cleanup. A failure preserves terminal status, exception
and call frames. A cleanup invariant failure cannot request a VM replay.
The external adapter's view and owner lifetime through host consumption
are unchanged.

Extra slots count toward the existing bound of 128. When that bound
cannot be met, or when a function contains a loop, the previous
outer-arena lowering is retained without a new admission rejection.
Repeated-site reuse follows in #1317, and earlier lexical release in #1313.


## Повторное использование слотов в циклах / Reused loop slots (#1317)

Поддерживаемые структурные циклы while/do/for используют те же
нулевые слоты кадра, а не отдельную арену на итерацию. Каждый слот
выделяется один раз на синтаксическое место. Повторный capture,
декларация или передача результата условной ветви сначала получает
или перемещает входную ссылку в отдельный временный дескриптор;
затем освобождает прежнюю ссылку слота и публикует новую. При ошибке
освобождения перемещаемый владелец возвращается в исходный слот.
Nullable проверяет только присутствие; отсутствующее поле не читается.

Для повторного результата producer или внутреннего вызова сначала
захватываются все аргументы и receiver. Затем старый выход
освобождается перед записью нового; при ошибке он остаётся пустым.
Локальные и формальные присваивания уже используют транзакционную
замену. При continue, break и вложенных циклах действуют обычные
структурные переходы, а опрос stop на обратном ребре направляет
терминальный статус в единый cleanup. Нормальный и ошибочный выход
не оставляют ссылок кадра, кроме успешно переданного результата.

Ограничение 128 слотов и прежний arena fallback остаются; новые
формы графа C не допускаются. Число живых аллокаций ограничено
статическими слотами и вложенными вызовами, а не числом итераций;
размер самих значений всё ещё определяется программой. Лексическое
и full-expression освобождение до повторного использования
остаётся #1313.

Supported structured while/do/for loops reuse the same zero-initialized
frame slots, one per syntax site, rather than one arena per iteration.
A repeated capture, declaration or conditional result acquires or moves
the incoming reference into a separate staged descriptor before dropping
the previous slot and publishing the replacement. If retirement fails,
a moved owner is restored to its source. Nullable reads only the present arm.

A repeated producer or internal-call output retires its previous owner
only after pinning every argument and receiver. Failure leaves that output
empty. Local and formal assignments use the existing transactional
replacement. Continue, break and nested loops keep their structured
edges; a stop checkpoint on the backward edge forwards the terminal
status to the same epilogue. All exits release the frame's remaining
owners except the successfully transferred result.

The 128-slot limit and previous arena fallback remain, with no newly
admitted C graph shapes. Live allocation count is bounded by static
sites and nested calls rather than iteration count; value sizes still
depend on the program. Earlier lexical/full-expression release beyond
site reuse remains #1313.


## Временные значения полного выражения / Full-expression temporaries (#1324)

Генератор регистрирует типизированные временные ячейки отдельно от
лексических владельцев и ячеек присваиваемых формальных параметров.
Перед полным выражением (выражение-оператор, initializer, return)
запоминается граница списка. После вычисления и использования результата
все созданные им owning temporaries освобождаются в обратном порядке.
Локальная переменная или private return уже получили свою ссылку;
захваченный операнд не освобождается до завершения выражения.

В условных выражениях и short-circuit регистрируются оба возможных
пути, но исполняется только выбранный; пропущенные ячейки остаются
нулевыми. При ошибке до конца полного выражения общий epilogue
освобождает оставшиеся владельческие ячейки, не читая результат.
Ошибки cleanup терминальны, после успешного private transfer результат
публикуется только после всех освобождений. Наблюдаемый callback следующего
выражения видит уже уменьшенные refcounts и освобождённые буферы.
Освобождение управляющих условий/switch описано ниже; выходящие lexical
locals относятся к #1326.

The emitter records typed temporary cells separately from lexical
owners and mutable-formal assignment cells. A mark precedes each full
expression (expression statement, initializer or return). After evaluation
and result consumption, its owning temporaries are dropped in reverse
order. A local or private return already owns its reference; captured
operands remain alive until the expression has finished.

Conditional and short-circuit paths register all possible sites, but
only the chosen path executes; unexecuted cells remain zero. A failure
before the boundary uses the same epilogue for remaining owned cells,
without reading a failed result. Cleanup failures are terminal, and
a successful private transfer is published only after cleanup. An
observable callback in the next expression sees the exact reduced
reference counts and freed buffers. Release of controlling conditions/switch is described below;
earlier release of exited lexical locals remains #1326.

## Управляющие выражения / Controlling expressions (#1325)

Условие if/while/for/do сначала вычисляет скалярную истинность, затем
освобождает свои owning temporaries перед выбранной ветвью, телом цикла
или выходом. Инкремент/step использует обычную границу полного выражения;
continue и back-edge poll не удерживают уже использованное временное
значение. Ошибка при вычислении или освобождении идёт в общий epilogue.

Switch сохраняет захваченный selector до окончания упорядоченного
сравнения: вычисление label может присвоить новое значение исходной
переменной, но не изменяет сохранённый owner. После чтения скалярного
сравнения освобождаются только временные ячейки данного label. Отдельный
диапазон selector освобождается перед входом в выбранную ветвь (в том
числе default) или при отсутствии совпадения. Лексические переменные
остаются живыми по правилам существующего кадра; их более раннее
освобождение относится к #1326.

An if/while/for/do condition first materializes scalar truth, then drops
its owning temporaries before the selected branch, loop body or exit.
The step uses the usual full-expression boundary; continue and the
back-edge poll do not retain an already consumed temporary. Evaluation
or cleanup errors converge on the existing epilogue.

Switch keeps the captured selector alive across ordered comparisons:
label evaluation can reassign the original binding without replacing
the pinned owner. Once the scalar comparison consumes its label, only
that label's temporary range is dropped. A separate selector range is
dropped on entry to a selected branch (including default) or when no
label matches. Lexical locals retain their existing frame lifetime;
earlier lexical release belongs to #1326. No new native admission or
ABI/status mapping is introduced, and paths without owning temporaries
retain the ordinary numeric C output. The existing invalid-substring
native failure remains terminal after entry rather than replaying the
VM's catchable INVALID_ARGUMENT.
