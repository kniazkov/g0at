# Native host services / Сервисы интерпретатора для нативного кода

## Русский

ABI версии 2 передаёт каждому адаптеру `const goat_native_context_v2_t *`.
Контекст содержит указатель на неизменяемую виртуальную таблицу
`goat_native_services_v2_t` и непрозрачный указатель `state`. Нативный модуль не знает
устройства состояния и не содержит реализации аллокатора.

Сейчас таблица содержит только три метода памяти:

- `allocate(state, size)` выделяет неинициализированную память, выровненную для
  фундаментальных типов C. Нулевой размер резервирует отдельный живой блок.
  Нехватка памяти и переполнение размера завершают процесс; NULL не возвращается.
- `deallocate(state, pointer)` освобождает живой блок этого контекста. NULL допустим.
- `deallocate_all(state)` освобождает все оставшиеся блоки и оставляет контекст
  пригодным для повторного использования. Повторная очистка безопасна.

Публичные inline-обёртки `goat_native_allocate`, `goat_native_deallocate` и
`goat_native_deallocate_all` только вызывают методы таблицы. В них нет `malloc`,
`free`, `ALLOC`, устройства списков или другой реализации управления памятью.
Пример внутри нативной функции:

```c
void *temporary = goat_native_allocate(context, 1024);
/* Использование temporary. */
goat_native_deallocate(context, temporary);
```

Реализация находится исключительно в интерпретаторе:
`src/model/native_services.c`. Методы используют штатные `ALLOC/FREE`, поэтому
нативные выделения учитываются в `get_allocated_memory_size`, попадают в отладочный
список и проверяются на повреждение защитных байтов. Заголовок списка и полезная
память составляют одно штатное выделение. Удаление блока занимает O(1), очистка O(n).

Для внешнего вызова VM создаёт пустой `native_memory_t` на стеке и связывает его с
таблицей через `init_native_context`. Инициализация не выделяет память. Все вложенные
функции сгенерированного модуля получают тот же контекст скрытым аргументом. После
сохранения результата в VM владелец вызывает полную очистку. Она выполняется также
при ошибке, неверном результате и выходе через ограничитель стека — до повтора на VM.

Полную очистку выполняет только владелец внешнего вызова. Вложенные функции могут
освобождать свои временные блоки, но не все блоки контекста. Указатели и контекст нельзя
сохранять после возврата. Освобождение чужого блока, двойное освобождение и копирование
состояния с живыми блоками нарушают контракт. Повышенное выравнивание сверх
фундаментального в этот контракт не входит.

Таблица общая и неизменяемая; состояние независимо для каждого внешнего вызова,
включая повторный вход. Разные контексты могут работать одновременно в разных потоках.
Один контекст используется одним потоком одновременно. Учёт памяти и отладочный
список штатного аллокатора синхронизированы, в том числе при смешивании обычных
`ALLOC/FREE` и вызовов через нативные сервисы.

`struct_size` описывает размер таблицы. Адаптер проверяет необходимый префикс методов
памяти, а не размер всей потенциально расширенной таблицы. Будущие сервисы, например
печать, можно добавлять в конец: их публичные обёртки также будут перенаправлять вызов
в интерпретатор. Печать и другие сервисы этим изменением не добавлены.

Экспорт — `goat_native_query_v2`; DLL/SO версии 1 нужно пересобрать. Передаваемые
значения пока числовые: интерфейс сервисов не зависит от строк. Независимый хост
может предоставить собственную таблицу, соблюдающую ABI; реализация всё равно
остаётся у хоста, а не в нативном модуле.

Тесты проверяют штатный счётчик и отладочный отчёт, повреждение защитного байта,
выравнивание, ленивость, освобождение отдельных блоков и всех остатков, повторное
использование, четыре потока, рекурсию и выход через ограничитель стека. Числовые
тестовые хосты передают таблицу-заглушку, которая аварийно завершает тест при любой
неожиданной аллокации: числовой код не должен требовать выделения памяти.

## English

ABI v2 passes a `const goat_native_context_v2_t *` to every adapter. It contains an
immutable `goat_native_services_v2_t` vtable and opaque per-invocation state. The native
module knows neither the state layout nor the allocation implementation.

The table currently exposes allocate, deallocate and deallocate_all. Public inline
wrappers only dispatch through these methods. They contain no malloc/free, ALLOC/FREE,
allocation lists or allocator implementation. Future services such as printing may be
appended to the table; consumers validate the required memory prefix using struct_size.
No printing service is implemented yet.

All allocation implementation resides in `src/model/native_services.c`, in the
interpreter. Its callbacks use standard ALLOC/FREE, preserving memory accounting,
debug allocation reports and trailer checks. One tracked allocation contains both
list header and payload. Individual release is O(1), bulk release O(n).

The VM binds a zero-initialized stack state to the shared immutable table, without heap
initialization. Nested generated functions borrow that same context. The outer owner
bulk-clears after consuming results, on success or failure, including stack-limit
recovery and before VM fallback. Callees may individually free owned temporaries, but
must not bulk-clear the caller's state or retain pointers beyond the outer call.

Allocation never returns NULL: OOM and size overflow are fatal. Zero size reserves a
distinct block. Memory is uninitialized and fundamentally aligned, including MinGW i386
extended scalars; explicitly over-aligned types are outside this contract. Freeing NULL
is harmless. Other pointers must identify live blocks from this context. Bulk cleanup
is repeatable; never copy live state. Independent contexts, including reentrant outer
calls, have separate state and can run concurrently. One context is thread-confined.
Standard allocator accounting and its debug list are synchronized across threads.

The query export is goat_native_query_v2; v1 DLL/SO files must be rebuilt. Values remain
numeric and the services are independent of strings. Standalone hosts supply their own
vtable; implementation stays in the host. Tests cover interpreter accounting, debug
reports and trailer checks, laziness, alignment, lifetime, concurrent use, recursion,
and stack-limit recovery. Numeric fixtures reject unexpected allocation requests.

String storage contracts / Контракты строковой памяти: [native-strings.md](native-strings.md).

## Разделяемые блоки / Shared blocks

В `native_types.h` определён `native_shared_t` (старый tag
`native_shared_block_t` сохранён): `references`, `size` и необязательный
`destroy`. На 64-битных ABI это 24 байта; дескриптор `native_string_t` не
меняется. `size` — байты исходной полезной области, без заголовка,
выравнивающего промежутка и данных аллокатора. Полезная область начинается
с фундаментально выровненного адреса (с учётом расширенного выравнивания
GCC i386). Даже нулевой размер создаёт заголовок с одной ссылкой, но без
доступных для чтения байтов.

`native_shared.h` объявляет операции статической библиотеки
`goat_native_shared_allocate`, `goat_native_shared_payload`,
`goat_native_shared_retain`, `goat_native_shared_release`. Они используют
существующий префикс сервисов памяти, никаких новых методов ABI нет.
Счётчик неатомарный, принадлежит одному потоку исходного контекста. Нулевой
указатель владельца означает заимствование: retain/release ничего не делают.
Переполнение суммы заголовка и полезного размера возвращает BAD_REQUEST без
аллокации, переполнение счётчика — RESOURCE_LIMIT без изменения, операция над
живым заголовком с нулевым счётчиком — BAD_REQUEST. Недостаточный префикс
сервисов возвращает ABI_MISMATCH до изменения счётчика, ошибка не публикует
выход. Нехватка памяти остаётся фатальной по контракту хоста.

Последний release сначала обнуляет счётчик, затем вызывает
`destroy(context, payload)`, если он указан, и только после возврата
передаёт исходный указатель заголовка в deallocate ровно один раз. Обработчик
может освобождать дочерние ресурсы, но не содержащий блок, не приобретать
его новую ссылку, не вызывать VM и не делать общую очистку. После последнего
release указатель недействителен; работа с уже освобождённым блоком не
предусмотрена. Срезы хранят владельца исходного блока, не меняя `size`.
Внешний владелец по-прежнему очищает остатки контекста. Генерация destroy,
срезов и локального освобождения, а также допуск циклов относятся к следующим
задачам: текущий генератор C ещё не создаёт эти заголовки.

---

The common `native_shared_t` in `native_types.h` keeps the previous
`native_shared_block_t` tag and has a reference count, original payload byte
size, and optional destructor. It is 24 bytes on supported 64-bit ABIs;
`native_string_t` is unchanged. The stored size excludes the header, alignment
padding and allocator metadata. Payload addresses have the host's fundamental
alignment, including the GCC i386 extension. Even a zero-size allocation has
one owning reference but no readable payload bytes.

`native_shared.h` declares the static library's allocate, payload, retain and
release helpers. They use only the existing memory-service prefix, with no new
ABI callbacks. References are non-atomic and confined to a single thread and
original context. NULL is a borrowed owner and retain/release are no-ops.
An unrepresentable combined size returns BAD_REQUEST without allocating.
Counter overflow returns RESOURCE_LIMIT without changing it; an operation on
a live zero-count header returns BAD_REQUEST. A missing required service prefix
returns ABI_MISMATCH before changing a count, and allocation errors leave the
output unchanged. Host OOM remains fatal by contract.

Final release sets the count to zero, calls the optional
`destroy(context, payload)`, then passes the original header pointer to
deallocate exactly once. Destructors can release child owners but may not free
or resurrect their containing block, enter VM bytecode or perform bulk cleanup.
The released pointer becomes invalid; stale-pointer operations are outside
the contract. Slices refer to their original owner without changing its size.
The outer owner still bulk-clears outstanding context allocations. Generated
destructors, slicing, local release and cycle eligibility are subsequent work:
this change does not create shared headers in generated C.

## Генерация разрушения по доказанной раскладке / Emitting destruction from a proved layout

Компилятор имеет отдельный генератор `c_generate_owned_payload` для уже
известной изменяемой C-структуры. Вход — доказанная полная раскладка её
полей и явный выбор единоличного или совместного владения корнем. Это не
вывод владения из типа Goat. Имена структуры, членов и префикса функций
задаёт backend, неизвестное владение, повтор поля, циклическое описание
вложенной структуры или превышение ограничений отклоняются до выдачи C.
Поля, владеющие единоличной памятью, должны действительно быть единственным
владельцем, а совместные поля — иметь свою владеющую ссылку. Заимствованные
и простые поля не уничтожаются.

Для разделяемого корня генерируется `allocate` через
`goat_native_shared_allocate` и `release` через общий счётчик. При
отсутствии вложенных владеющих полей указатель destroy равен NULL. Для
доказанно единоличной структуры allocate запрашивает ровно sizeof структуры
без заголовка; её release освобождает вложенное содержимое и исходный адрес.
Обе аллокации инициализируют полезную область нулевым агрегатом, публикуя
результаты лишь при успехе. C-проверка выравнивания отвергает структуры с
повышенным выравниванием, не гарантированным аллокатором. Выходные ячейки принадлежат вызывающему коду
и не перекрываются. Допустимый сгенерированный callback `destroy` не
освобождает содержащий блок, не вызывает VM, не делает общую очистку.

Владеющие поля освобождаются в обратном порядке описания. Общий указатель
снимает одну ссылку. У строкового среза освобождается только owner, не
внутренний data. Для nullable строк проверяется has_value, отсутствующее
значение не читается. Вложенная структура по значению очищается на месте,
а вложенная доказанно единоличная структура после очистки освобождается
по своему исходному указателю. Состояние после частичной инициализации
должно оставаться корректным: неинициализированные владеющие поля
сохраняют нули до записи фактического владения.

Этот генератор проверяется компиляцией действительно сгенерированного C
и исполнением с реальными сервисами интерпретатора: два владельца
разделяют дочерний блок (в том числе с собственным сгенерированным destroy),
срез удерживает прежний owner, неактивное nullable
поле не читается, последний освобождает исходные блоки ровно один раз.
Обычные функции Goat пока не получают новую нативную раскладку массивов,
объектов или окружений: потребители генератора относятся к последующим
задачам по окружениям (#913–927) и переносу графов (#935 и далее).
Допуск циклов по-прежнему относится к #877. ABI, GC и существующий
генератор обычных функций не меняются.

---

The compiler exposes a reusable `c_generate_owned_payload` emitter for an
already declared mutable C payload. Its inputs are a complete, proven member
layout and an explicit shared/exclusive root choice, not an inference from a
Goat type. Backend-owned identifiers are validated; unknown ownership,
duplicate fields, recursive inline descriptions and oversized plans fail
transactionally without partial output. Each exclusive field must truly own
its unique allocation, and each shared field must have acquired its own
reference. Borrowed and plain fields are not destroyed.

A shared root uses the common shared allocation/release operations. A plain
payload has no destroy callback. A proven exclusive root instead allocates
exactly sizeof its struct, with no header, and releases its members and
original address directly. Both allocation helpers zero-initialize the
aggregate and publish distinct caller-owned output cells only after success.
A C static assertion rejects payloads requiring alignment beyond the allocator contract.
The generated destroy callback never frees its containing block, enters the
VM or bulk-clears a context.

Owned fields are destroyed in reverse declaration order. A shared block drops
one reference; a string view releases its original owner, never an interior
data pointer. A nullable string's inactive payload is never read. Embedded
layouts are destroyed in place; an exclusive nested payload releases its
owned members before its original pointer is deallocated. Partial construction
must leave uninitialized owning fields zero until ownership is established.

Tests compile the actual emitted C and execute it through real interpreter
memory services, including two owners of one child with its own generated
destructor, offset views, inactive
nullable storage, exact last-release behavior and headerless exclusive
allocation. Ordinary Goat composite or closure lowering is not yet enabled
by this emitter. Its future consumers belong to the closure/environment work
(#913–927) and external result graph work (#935 onward). Cycle eligibility
remains #877. Existing ABI, GC, and ordinary generated code are unchanged.

## Проверка байтовой границы удержания (#1285)

Символьная оценка #1284 ещё не выражена в байтах. Для явного, полного плана
размещений `c_generate_retention_guard` принимает уникальные идентификаторы
мест, конкретные доказанные C layout, вид владения и доказанную конечную
кратность за внешний вызов. Один общий потомок представлен одним местом
размещения, независимо от числа ссылок. Сумма кратностей должна совпадать
с независимо заданной символьной верхней границей; неизвестный layout,
неизвестная кратность, неполный план, дублирующий идентификатор и переполнение
при валидации не порождают даже частичного C. Устранение размещений требует
нового доказанного плана.

Сгенерированный `prefix_check(limit, bytes)` использует фактические
`sizeof` и `_Alignof` целевого C. `goat_native_shared_allocation_size`
вычисляет тот же заголовок и выравнивающий отступ, что и выделение shared.
`goat_native_retention_add` проверяет размер, выравнивание, произведение
на кратность и сложение с предыдущей суммой в пределах заданного лимита.
Для exclusive учитывается только размер конкретной структуры. Это размер
запросов к контекстному аллокатору, без его внутренней служебной памяти.
Обе функции не выделяют память и не изменяют выход при отказе.

Явный адаптер обоих ABI может вызвать сгенерированную проверку до выполнения
тела. Проверка может уже исполняться внутри входной функции адаптера и не
является универсальной проверкой хоста до вызова адаптера. Любой отказ
сгенерированной проверки даёт терминальный BAD_REQUEST: legacy RESOURCE_LIMIT
для PURE-функции допускает повтор в VM, поэтому не используется как статус
отказа адаптера. При отказе не выделяется память, тело не выполняется, результат
не записывается. Неподдерживаемые обычные Goat-композиты по-прежнему не
допускаются. Привязка проверки к будущему реальному lowering и общий
предвходовой механизм хоста не заявляются выполненными.

## Checked retained-byte bound (#1285)

The symbolic result from #1284 is not a byte size. For an explicit complete
placement plan, `c_generate_retention_guard` accepts unique site identities,
concrete proved C layouts, ownership kinds and proved finite outer-call
multiplicities. A shared descendant has one placement site, irrespective of
its number of incoming references. Multiplicities must account for the
independently supplied symbolic upper bound; unknown layouts or multiplicity,
an incomplete plan, duplicate sites and validation overflow publish no partial
C. Eliminating placements requires a new independently proven plan.

The emitted `prefix_check(limit, bytes)` uses actual target C `sizeof` and
`_Alignof`. `goat_native_shared_allocation_size` uses the same shared header
and alignment padding as allocation itself. `goat_native_retention_add`
checks size, alignment, the multiplication by multiplicity, and addition
to the previous total against the requested limit. An exclusive layout
contributes its concrete struct size only. These are context allocator
request bytes, not internal host allocator bookkeeping. Both helpers are
allocation-free and leave the output unchanged on failure.

An explicit adapter for either ABI can invoke the generated guard before its
native body. The adapter entry itself may already have been reached: this is
not a universal host pre-invoke gate. Every emitted guard rejection maps to
terminal BAD_REQUEST, since legacy RESOURCE_LIMIT on a PURE descriptor may
permit VM replay. Rejection performs no body work or allocation and does not
publish a result. Unsupported ordinary Goat composites remain inadmissible.
Integration with their eventual lowering and a general host pre-invoke
mechanism are not claimed by this proof.

## Общая очистка удержанных циклов (#1283)

Испытание использует сгенерированные функции размещения и проверки байтовой
границы для конкретной пары, а не обычное lowering объекта Goat. Три пары
создаются во вложенных C-вызовах в одном внешнем контексте. Обе вершины
каждого цикла удерживают один общий блок, который в свою очередь владеет
отдельным exclusive-потомком. Исходные ссылки на пары отпускаются; сильные
ссылки между вершинами остаются. Никто не запускает деструкторы циклов,
не освобождает отдельные размещения и не вызывает вложенный `deallocate_all`.

Реальные вызовы VM проходят через legacy-дескриптор и через module
специализацию с доверенным тестовым разрешителем. В обоих случаях работают
штатные сервисы контекстной памяти и общий выход хоста. Внутреннее,
ограниченное текущим OS-потоком наблюдение теста записывает именно
выданные хостом адреса, их размеры и фактические освобождения во время одного
прохода общей очистки; callback не изменяет память и не входит в VM. Оно не
является частью публичного ABI и отсутствует в обычном исполнении без
установленного тестового scope.

Нормальное завершение и перехваченное или неперехваченное исключение
DIVISION_BY_ZERO освобождают все 12 исходных блоков ровно один раз.
VM видит тот же результат обработчика или то же неперехваченное исключение,
что и без нативного кода. Переполнение доказанной явной границы
приводит к терминальному BAD_REQUEST до размещений; повтор VM запрещён.
В module ABI отдельно проверяется отказ существующего host entry guard:
нет входа в адаптер и разрешения символа, исполнение остаётся в VM.
Обычный неподдерживаемый составной код не получает native entry.
Новый сборщик циклов, изменение политики деструкторов и общий lowering
составных значений не вводятся.

## Outer cleanup of retained cycles (#1283)

The fixture uses compiler-generated placement and byte-guard functions for an
explicit pair layout, not ordinary Goat object lowering. Three pairs are
created by nested C calls in a single outer context. Both vertices of each
cycle retain the same shared child, which in turn owns a separate exclusive
grandchild. The initial pair owners are dropped while the strong cycle edges
remain. No cycle destructor is invoked, no individual placement is freed and
no nested `deallocate_all` is called.

Real VM calls use a legacy descriptor and a module specialization with a
trusted fixture resolver. Both run production context memory services and
outer-host completion. An internal scoped test observation, confined to the
installing OS thread, records the actual original addresses returned by the
host, requested sizes and exact frees during one bulk sweep. Its callback
does not mutate memory or reenter the VM. It is not part of the public ABI
and no observer is present in ordinary execution.

Normal completion and both caught and uncaught DIVISION_BY_ZERO each free
all 12 original blocks exactly once. The language exception produces the
same handler result or uncaught exception as the VM oracle. An overflow in the explicit byte guard produces terminal
BAD_REQUEST before any allocation; there is no VM replay. Module dispatch
also tests the existing host entry guard rejecting before resolver or adapter
entry, leaving execution in the VM. Ordinary unsupported composite C
lowering still supplies no native entry. No cycle collector, new destructor
policy or general composite native representation is introduced.

## Передача владения строкой / String ownership transfer (#1293)

Внутренний `native_string_t` допускает заимствование без изменения счётчика:
вызывающая сторона сохраняет данные живыми до завершения вызова, в том числе
при вычислении последующих аргументов. Копирование самого дескриптора не
создаёт владение. При сохранении или возврате за пределы заимствования
`goat_native_string_acquire` приобретает одну ссылку на существующий
`owner` (в том числе для среза). Если владельца нет, непустой вид копируется
в новый совместно управляемый блок с завершающим нулём; встроенные нулевые
единицы сохраняются. Только явное доказательство статического срока жизни
(`static_storage`) позволяет вернуть непустую строку без владельца и без
копирования. Пустая строка без владельца не требует выделения.

`goat_native_string_move` передаёт имеющееся владение из исходного
дескриптора в отдельную ячейку результата и обнуляет источник; счётчик
не меняется. Передавать заимствованный дескриптор как собственный нельзя.
`goat_native_string_drop` освобождает ровно свою ссылку на исходный блок,
а не адрес среза, и обнуляет дескриптор только при успехе. Варианты
`goat_native_nullable_string_*` не читают неактивное поле и сохраняют
различие null и присутствующей пустой строки. Выходная ячейка должна быть
отдельной и не содержать живого владения; при ошибке результат не
публикуется, исходное владение сохраняется. Ссылка остаётся внутри
исходного контекста и треда.

Это операции статической библиотеки, а не новые сервисы хоста или новые
ABI-поля. Сгенерированный деструктор явного C-layout проверен в цепочке
вложенных вызовов, но обычное понижение строк Goat пока использует прежние
view и очистку внешнего контекста; миграция генератора и локальные
освобождения выделены в #1294 и #1295.

A borrowed `native_string_t` at call entry does not increase the reference
count. The caller keeps the backing data alive during the call, including
when evaluating later arguments. Descriptor assignment alone is not ownership.
`goat_native_string_acquire` obtains one reference to an existing owner,
including an interior slice, before the borrowed lifetime ends. A nonempty
ownerless view is copied to a new shared block with a terminal zero unless
the caller explicitly proves static storage (`static_storage`); embedded
zero code units are preserved. Ownerless empty strings require no allocation.

`goat_native_string_move` transfers an existing owned reference into a
distinct output cell and clears the source without incrementing or decreasing
the count. A borrowed alias must not masquerade as an owning source.
`goat_native_string_drop` releases one reference to the original block,
never its interior data pointer, and clears the descriptor only on success.
The nullable counterparts never read an inactive payload and preserve null
versus a present empty string. Output cells must be distinct and unowned;
errors leave them and the original ownership unchanged. References stay in
the original context and thread.

These are additive static-library operations, not host ABI services or new
wire fields. Compiler-emitted explicit C-layout cleanup is exercised in
nested calls; ordinary Goat string lowering still uses its existing views
and outer-context cleanup pending #1294 and #1295.
