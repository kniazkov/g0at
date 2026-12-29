# Ownership of parallel Goat VMs

Two host threads can each create and destroy a separate Goat VM. The VM owns
its execution and initialization locks, module scopes, managed heap, roots,
pools, and string cache. A `Process` prototype and the object returned by
`Process.current()` belong to that VM. An execution thread created by
`spawn` uses its creator's VM, not a new one.

Runtime-wide prototypes, property names, small integers, and builtin descriptors
remain shared only if they contain no VM-owned mutable state. A short one-time
publication guard protects cold construction of immutable shared tables and
objects. Readers acquire the completed table, never use a partly initialized
entry as a readiness flag. Subsequent reads do not lock either VM. Per-VM
property values, including the `arguments` array, are not cached in shared
descriptors.

The internal test starts cold VMs on separate OS threads, checks separate
arguments, scopes and root registries, rejects a foreign root token, and verifies
that the remaining VM still works after the other is collected and destroyed.
It also runs the actual Goat `spawn` and `join` builtins. The public
`Process.create()` API is not introduced here.

# Владение параллельными VM Goat

Два треда ОС могут создать и уничтожить по отдельной VM Goat. У каждой VM свои
блокировки исполнения и инициализации, окружения модулей, управляемая куча,
корни, пулы и строковый кеш. Прототип `Process` и объект, возвращаемый
`Process.current()`, принадлежат этой VM. Тред, запущенный через `spawn`,
использует VM создателя, а не новую VM.

Общими остаются только прототипы, имена свойств, малые целые и дескрипторы
встроенных функций, которые не содержат изменяемого состояния отдельной VM.
Короткая однократная публикация защищает холодное создание неизменяемых таблиц
и объектов. Чтение начинается после публикации всей таблицы; заполненный
первый элемент не считается признаком готовности. Повторные обращения не
берут блокировки VM. Значения свойств отдельных VM, включая массив
`arguments`, не кешируются в общих дескрипторах.

Внутренний тест запускает холодные VM на отдельных тредах ОС, проверяет
независимость аргументов, окружений и реестров корней, отвергает чужой
дескриптор корня и проверяет работу оставшейся VM после GC и уничтожения
другой. Он также запускает настоящие `spawn` и `join` Goat. Публичный
`Process.create()` здесь не добавляется.

## Lexical proof for a child entry function (#1022)

The analyzer marks a function as parent-independent only on positive evidence
from the original bound syntax. Each lexical read or write is checked against
its declaration, including arguments, hidden loop/catch binders and implicit
local declarations. For every enclosing function whose boundary the
reference crosses, the mark is cleared. A declaration inside the outer
function stops this process there: a nested closure may capture that cell
without making the outer function depend on the parent process.

A built-in resolved to the synthetic root built-in declaration (for example
`println`) is allowed, since the child has its own root built-ins. A variable
named `println` in a surrounding lexical scope is not the built-in. Unknown
bindings, runtime prototype lookup and unresolved receiver names are treated
conservatively as no proof. Both reads and writes count, and both mutable
and constant variables count regardless of their values. All nested function
bodies are inspected, including unreachable and uncalled bodies; constant
folding, removal of unused declarations and unreachable code cannot turn
an absent proof into a positive one. The pass runs with optimizations off
as well as on, and resets evidence on reanalysis.

For example, the outer function below is independent, the inner one is not:

```goat
const worker = func() {
    const message = "hello";
    return func() { println(message); };
};
```

Moving `message` outside `worker` makes neither function independent.
This analysis introduces no restriction on ordinary same-VM closures and
does not authorize execution in a child by itself. At this step the evidence
is available only on bound AST function nodes; transporting it through
bytecode/module metadata and runtime functions is #1023, and
`Process.create` diagnostics are #1024. The regression
`function parent independence` in `core.unit` checks the proof before/after
optimization independently of those future features.

## Лексическое доказательство для функции дочернего процесса (#1022)

Анализатор отмечает функцию как независимую от родителя только при наличии
доказательства по исходному дереву с привязками. Каждое чтение или запись
проверяется по объявлению, включая параметры, скрытые переменные циклов
и catch, неявные локальные объявления. Признак снимается у каждой
охватывающей функции, границу которой пересекает обращение. Объявление
внутри внешней функции останавливает этот процесс: вложенное замыкание
может захватывать такую ячейку, не делая внешнюю функцию зависимой от
родительского процесса.

Имя, привязанное к синтетическому встроенному объявлению корневого окружения
(например, `println`), допустимо: дочерняя VM получит собственные
встроенные функции. Переменная с именем `println` во внешнем лексическом
окружении не является встроенной функцией. Неизвестная привязка,
динамический поиск по прототипам и неразрешённое имя получателя
консервативно означают отсутствие доказательства. Учитываются чтения
и записи, `var` и `const` независимо от значения. Проверяются все
вложенные тела, даже недостижимые или невызываемые; свёртка констант,
удаление неиспользуемых объявлений и недостижимого кода не могут
превратить отсутствие доказательства в его наличие. Проход работает
при включённой и выключенной оптимизации и сбрасывает признаки
при повторном анализе.

Например, внешняя функция ниже независима, внутренняя — нет:

```goat
const worker = func() {
    const message = "hello";
    return func() { println(message); };
};
```

Если вынести `message` наружу, доказательства не будет у обеих функций.
Обычные замыкания в одной VM разрешены по-прежнему. Этот шаг сам по себе
не разрешает запуск дочерней VM: доказательство пока хранится только
в AST, его перенос в байткод, метаданные и исполняемые объекты относится
к #1023, диагностика `Process.create` — к #1024. Регрессионный тест
`function parent independence` в `core.unit` проверяет вывод анализатора
до/после оптимизации независимо от будущих возможностей.

## Transporting the proof to executable functions (#1023)

A compiler emits the positive proof only on the FUNC instruction belonging to
the bound body proven by the #1022 pass. GOATBC01 instruction flags are zero
except the known FUNC bit 0. Module manifests mirror that bit with the optional
`parentIndependent: true` field on the corresponding function ID and instruction.
The reader rejects an unknown flag, a non-FUNC flag, a non-true field or either
direction of manifest/image disagreement. Old zero-flag bytecode and manifests
without the field still execute normally, but never provide proof. Old readers
reject new proof-bearing artifacts; the unchanged bytecode version intentionally
does not make an old reader silently accept new metadata. The reserved function
table word remains zero; no native ABI or pointer is serialized.

FUNC copies this evidence and its code identity into the dynamic function object
before publishing that object. It is independent of the alias, containing field,
array, call receiver, native adapter, or observed value. Copying a function's
code identity within the existing same-VM transfer mechanism preserves its proof.
The common object query returns false for missing, unknown or unproven metadata,
non-function objects, builtin values and lazy initializer closures. Normal
same-VM calls, loads and repeated execution are unchanged.

The compiler evidence and mainHash are consistency checks, not cryptographic
authentication of authorship. A malicious producer could forge an otherwise
valid artifact. Future child-process copying must never carry parent lexical
cells, object addresses or VM pointers across heaps, irrespective of this
evidence. No Process.create authorization or diagnostics are added here.

The `function proof images` and `function proof modules` cases in `core.unit`
exercise source, serialized image, validated GBIN, fresh VMs, array/method values,
copies, nested captures and old artifacts. `integration.module_bytecode`
covers mismatched bodies, malformed metadata and flags; `native.native_call`
checks the same positive and negative evidence for native-bound function
objects.

## Перенос доказательства в исполняемые функции (#1023)

Компилятор записывает положительное доказательство только в инструкцию FUNC
того тела, для которого проход #1022 его получил. Флаги GOATBC01 равны нулю,
кроме известного бита 0 у FUNC. Манифест модуля отражает этот бит необязательным
полем `parentIndependent: true` у соответствующих ID функции и инструкции.
Читатель отклоняет неизвестные флаги, флаг у другой инструкции, значение поля
отличное от true и любое несовпадение манифеста и образа. Старый байткод с
нулевыми флагами и манифест без поля по-прежнему выполняются, но не дают
доказательства. Старые читатели отвергают новые артефакты с доказательством;
сохранение номера версии не означает молчаливого согласия старого читателя
с новыми метаданными. Reserved записи функции остаётся нулевым; ABI и
указатели не сериализуются.

FUNC переносит это доказательство и идентификатор тела в динамический объект
функции до публикации объекта. Признак не зависит от псевдонима, поля,
массива, получателя вызова, нативного адаптера или наблюдаемого значения.
Копирование идентификатора в существующем механизме переноса внутри одной VM
сохраняет доказательство. Общий запрос объекта возвращает false при отсутствии
или неизвестности доказательства, для не-функций, встроенных функций и
ленивых замыканий инициализации. Обычные вызовы, загрузки и повторное
исполнение в одной VM не меняются.

Вывод компилятора и mainHash обеспечивают согласованность, но не
криптографическую аутентификацию автора. Злонамеренный изготовитель может
подделать формально валидный артефакт. Будущий перенос в дочернюю VM не должен
переносить ячейки лексического окружения, адреса объектов и указатели
родителя между кучами независимо от такого доказательства. Разрешение
запуска и диагностика Process.create здесь не реализованы.

Тесты `function proof images` и `function proof modules` в `core.unit`
проверяют исходник, сохранённый образ, валидированный GBIN, новые VM,
значения в массиве/методе, копии, вложенные захваты и старые артефакты.
`integration.module_bytecode` покрывает несовпадение тел, неверные поля и
флаги; `native.native_call` проверяет тот же положительный и отрицательный
признак у объектов функций с нативными привязками.

## Entry admission before child creation (#1024)

After binding and lexical proof, the compiler recognizes a direct `create`
member call on the real root `Process` prototype, including an eagerly
initialized immutable alias. A known function literal or immutable alias of a
function without positive independence evidence is an error at the call site,
with or without optimizations. A shadowed `Process`, user-defined `create`, or
prototype-dependent lookup is not mistaken for the builtin. Ordinary calls of
closures remain valid. Unknown values (including runtime array indexing and
mutable bindings) still require runtime admission; a string entry follows the
separate filename path.

The VM-side gate validates the actual borrowed parent value before any child
allocation, transfer, file access or execution. A function needs a real
non-lazy executable identity and positive transported proof in that VM;
legacy zero flags, captured closures, builtin functions, foreign VM objects and
other non-string values yield `Exceptions.INVALID_ARGUMENT` in the parent.
A filename string and a proven function are distinct successful classifications.
This gate does not execute either entry, grant a new runtime callable, or
implement public `Process.create` itself; the later creation implementation
must invoke it before allocating the child and propagate its operation result.

## Допуск точки входа до создания дочернего процесса (#1024)

После привязки имён и лексической проверки компилятор распознаёт прямой
вызов метода `create` у настоящего корневого прототипа `Process`, в том числе
через заранее вычисленную неизменяемую ссылку. Если известная функция (литерал
или неизменяемая ссылка) не обладает доказательством независимости, выдаётся
ошибка в месте вызова при любой настройке оптимизации. Затенённый `Process`,
пользовательский `create` и динамический поиск через прототипы не считаются
встроенным методом. Обычные вызовы замыканий разрешены. Неизвестные значения
(в том числе индекс массива во время исполнения и изменяемые переменные)
обязательно проверяются при исполнении; строковый вход означает отдельный
путь обработки файла.

Внутренняя проверка VM принимает заимствованное фактическое значение родителя
до выделения дочерней VM, переноса, обращения к файлу или выполнения кода.
Функция должна иметь настоящий идентификатор исполняемого нелени́вого тела и
положительный признак независимости в этой VM. Старый нулевой флаг, захват,
встроенная функция, объект другой VM и иное нестроковое значение приводят к
`Exceptions.INVALID_ARGUMENT` у родителя. Имя файла и доказанная функция
различаются при успешной проверке. Она не выполняет вход, не вводит новую
встроенную функцию и не реализует публичный `Process.create`; будущая
реализация создания вызывает её перед выделением дочерней VM и передаёт
родителю результат проверки.

## Immutable executable leases (#1257)

The compiled or decoded bytecode allocation is owned by an atomic reference
count. Each fresh runtime wrapper retains the immutable wire bytes and has its
own declaration identity and native binding slots. Releasing the producer
wrapper does not invalidate the other wrappers. For standalone code, the
explicit retention path also retains immutable native function descriptors,
which in turn retain the mapped library. It copies descriptor references into
fresh slots, never a declaration identity or parent closure. The parent must
hold a stable source wrapper while creating a lease; it is not safe to retain
from a concurrently destroyed pointer. The normal empty-wrapper path does not
copy any native bindings.

A full validated module graph can likewise be independently retained from a
snapshot. Its immutable checked metadata, dependency edges, resource/archive
content, bytecode and native payloads survive the snapshot's VM and loader.
A graph lease does not keep module scopes, objects, initializer state, native
loader state, or thread registrations. Runtime state and resource caches must
be destroyed before the graph lease that protects borrowed container bytes.
The last graph reference releases the graph; an independently retained bytecode
wrapper may still keep its wire allocation alive. No child entry or initializer
is run by retaining code. Cross-VM managed object references remain forbidden
by #556.

## Удержание неизменяемого исполняемого кода (#1257)

Память скомпилированного или декодированного байткода имеет атомарный счётчик
ссылок. Каждая новая runtime-обёртка удерживает неизменяемые байты образа и
имеет собственные идентификатор объявлений и слоты native-привязок. Удаление
исходной обёртки не делает остальные недействительными. Для самостоятельного
байткода отдельная операция удержания сохраняет также ссылки на неизменяемые
дескрипторы нативных функций, удерживающие загруженную библиотеку. Ссылки
копируются в новые слоты, но не переносятся идентификатор объявлений и
замыкание родителя. Обёртка-источник должна оставаться стабильной при получении
ссылки; захватывать уже уничтожаемый указатель нельзя. Обычная пустая
обёртка не наследует native-привязки.

Проверенный полный граф модулей также допускает независимое удержание из
снимка. Его неизменяемые проверенные метаданные, рёбра зависимостей, содержимое
ресурсов и архивов, байткод и нативные данные переживают уничтожение VM и
загрузчика снимка. Такая ссылка не удерживает окружения, управляемые объекты,
состояние инициализации, состояние нативного загрузчика или регистрации тредов.
Сначала уничтожаются runtime-состояние и кеши ресурсов, затем ссылка графа,
сохраняющая заимствованные байты контейнера. Последняя ссылка освобождает граф;
независимая обёртка байткода может всё ещё удерживать его образ. Получение
ссылки не запускает точку входа или инициализаторы. Ссылки на управляемые
объекты других VM запрещены по #556.

## Cold child preparation (#1258)

Every owned immutable bytecode allocation now has a non-reused runtime identity.
A dynamic function records that identity in addition to its module-local function
ID and the compiler proof at `FUNC`. A same-VM clone copies the identity, but
another allocation with the same bytes and numeric ID cannot stand in for the
original. The identity is not encoded into the wire format or a parent pointer.
The cold constructor checks the actual function, its declaring VM/module, exact
image, table entry/body, parameter count and positive proof before retaining code.

A standalone preparation retains an independent code wrapper. A module preparation
retains the validated graph and builds a new snapshot without reopening files,
with its own process, file scopes, resource caches, import bindings and empty
native loader state. The child gets freshly allocated parameter names from the
validated descriptors, a closure rooted only in its own new root/file scope and
an explicit GC root for the entry object. No parent cells, arguments, managed
objects or mutable loader state are transferred. Both heaps may collect while the
child is cold; after parent destruction the child's code and entry remain live.
No language initializer, worker function, OS worker or active host registration
is started. The file-string route and argument graph copying are separate tasks.

Preparation has internal cancellation checkpoints after the code lease, idle VM,
entry object and root. Failure clears the result, releases partially built roots,
objects, runtime and immutable leases in that order. The path is previously
resolved by the caller; the constructor performs no file lookup. Execution of the
prepared entry and the public `Process.create` remain separate steps.

## Холодная подготовка дочерней VM (#1258)

Каждое выделение неизменяемого байткода получает собственный неповторяемый
runtime-идентификатор. При `FUNC` динамическая функция хранит его вместе с
локальным идентификатором функции и доказательством компилятора. Копия функции
в той же VM сохраняет идентификатор, но другое выделение с теми же байтами и
номером функции не заменяет исходное. Идентификатор не сериализуется и не
является указателем на объект родителя. Холодный конструктор проверяет реальную
функцию, её VM/модуль, точный образ, запись таблицы и тело, число параметров и
положительное доказательство до удержания кода.

Для самостоятельного байткода удерживается независимая обёртка. Для модуля
удерживается проверенный граф и создаётся новый снимок без повторного открытия
файлов, со своей VM, окружениями файлов, кешами ресурсов, привязками импорта
и пустым состоянием нативного загрузчика. Имена параметров создаются в куче
ребёнка из проверенных дескрипторов; замыкание указывает только на его новое
корневое/файловое окружение, функция удерживается явным корнем GC. Не переносятся
ячейки родителя, аргументы, управляемые объекты или изменяемое состояние
загрузки. GC обеих VM безопасен; после уничтожения родителя образ и функция
ребёнка остаются действительными. Не запускаются языковые инициализаторы,
функция входа, OS worker или регистрация работающей VM. Путь входа из строки
и копирование графа аргументов остаются отдельными задачами.

Внутренние точки отмены расположены после удержания кода, создания холодной VM,
объекта функции и корня. Отказ оставляет пустой результат и освобождает частично
созданные корни, объекты, runtime и ссылки на неизменяемые данные в этом порядке.
Путь запуска заранее разрешён вызывающей стороной; конструктор не ищет файлы.
Выполнение подготовленной функции и публичный `Process.create` добавляются позже.

## Deferred first call in the cold VM (#1259)

An explicit host admission consumes a prepared cold child exactly once. Every
actual argument must already belong to that child or be an immutable shared
value; a foreign argument is refused before admission, and no graph copying
happens here. After admission a stopped child returns its stop code, even if
no first instruction has run. The child enables VM-local exit before any user
code or native adapter executes. The ordinary CALL bootstrap shared with
program workers supplies the actual arguments, scopes and receiver-free entry;
a private return sentinel ends the host first call without executing the
surrounding file body. GC participants, cleanup scopes and thread completion
follow the existing execution paths. No separate OS worker or public
`Process.create`/`start` is introduced by this internal host call.

For standalone images the independently retained native descriptors remain
available; off mode uses bytecode and required mode refuses absence of a native
entry descriptor. For a module the child prepares its own lazy native loader
from the retained graph, not the parent loader or original archive paths. In
required mode it checks the actual declaring module and entry function for a
compatible specialization, even when the root module itself has no native
variant. The normal CLI still checks root-owned native specializations exactly
as before. Native argument guards, resource retry and terminal errors follow
the existing dispatcher; required admission does not promise a matching guard
for every possible actual argument. A loader refusal consumes the one-shot
child without executing its function. The prepared module's file initializers
are not implicitly run to reconstruct the independent entry; later explicit
imports/includes from executed code retain their normal initializer semantics.

## Отложенный первый вызов в холодной VM (#1259)

Явное разрешение хоста потребляет подготовленный экземпляр ровно один раз.
Каждый фактический аргумент уже принадлежит дочерней VM или является общим
неизменяемым значением; чужой аргумент отвергается до допуска, копирования графа
здесь нет. После допуска заранее остановленный ребёнок возвращает свой код
остановки, даже если ни одна инструкция не исполнилась. Локальный для VM exit
включается до пользовательского кода и нативного адаптера. Первый запуск
использует обычный bootstrap CALL, общий с исполняющими тредами: фактические
аргументы, окружение и функция без receiver. Специальный адрес возврата
завершает host-вызов без исполнения внешнего тела файла. Участники GC, очистка
ресурсов и завершение тредов используют прежние пути. Отдельного системного
worker и публичных `Process.create`/`start` этот внутренний вызов не создаёт.

Для самостоятельного образа доступны независимо удержанные нативные
дескрипторы; режим off использует VM, required отвергает отсутствие дескриптора
точки входа. Для модуля ребёнок настраивает свой ленивый загрузчик из удержанного
графа, без загрузчика родителя и повторного открытия архивов. Required проверяет
совместимую специализацию фактического объявляющего модуля и функции, даже если
корневой модуль не имеет native-варианта. Обычный CLI по-прежнему проверяет
специализации корневого модуля. Проверки аргументов, retry при ограничениях
ресурсов и терминальные ошибки подчиняются прежнему диспетчеру; допуск required
не обещает совпадения guard для любых аргументов. Отказ загрузчика потребляет
экземпляр без исполнения функции. Инициализаторы файлов подготовленного
модуля не запускаются неявно для восстановления независимой точки входа;
последующие явные import/include исполняемого кода сохраняют своё обычное
поведение.

## Coherent argument graph snapshot (#1026)

Cold preparation captures positional arguments exactly once, before entry
admission. `copy_process_arguments` is independent of entry selection and is
shared by the two future create forms. One identity table covers every argument;
its iterative worklist registers each shell as a child GC root before visiting
any outgoing edge. The final positional array owns the graph, including aliases
and cycles. The temporary roots are removed only after that array is rooted.
Scalar values (including null, characters and exact string contents), arrays
(including read-only arrays), and plain `ByteArray` payloads are supported. The
latter copy their length and all bytes, including zeros. Custom object fields,
prototypes, and functions are deliberately rejected at this stage rather than
silently discarded; later transfer stages extend shell/edge handling.

The caller holds the parent execution lock from the first read through completion
of the snapshot. The lock also serializes native and ordinary `ByteArray` writes
(#678). A competing writer cannot mutate part of the source graph midway. The
child is exclusively owned and idle; the snapshot never executes Goat code,
keeps no parent reference, and can survive destruction of the parent. The child
admits only its saved positional values (no repeated copy at first call). A
failed or cancelled traversal removes its temporary roots and collects the
partially wired graph, including cycles. The managed allocator's existing
allocation-failure policy remains unchanged.

## Согласованный снимок графа аргументов (#1026)

Холодная подготовка захватывает позиционные аргументы ровно один раз до допуска
точки входа. `copy_process_arguments` не зависит от выбора точки входа и будет
общим для двух будущих форм create. Одна таблица соответствия обслуживает все
аргументы; итеративная очередь регистрирует каждую заготовку как корень GC
дочерней VM до обхода исходящих рёбер. Итоговый массив позиций удерживает граф,
включая общие узлы и циклы. Временные корни снимаются только после регистрации
итогового массива. Поддерживаются простые значения (включая null, символы и
точное содержимое строк), массивы (в том числе доступные только для чтения) и
обычный `ByteArray`, у которого копируются длина и все байты, в том числе
нулевые. Пользовательские поля, прототипы и функции на этом шаге явно отвергаются,
а не теряются молча; последующие шаги расширят обработку заготовок и рёбер.

Родительский execution lock удерживается с первого чтения до окончания снимка.
Этот же lock синхронизирует обычную и нативную запись в `ByteArray` (#678).
Конкурирующий писатель не может изменить часть исходного графа посреди копирования.
Дочерняя VM находится в холодном состоянии и имеет одного владельца: снимок не
исполняет Goat-код, не сохраняет родительские ссылки и переживает уничтожение
родителя. Первый вызов получает только сохранённые позиции без повторного
копирования. При ошибке или отмене временные корни снимаются, частичный граф,
включая циклы, собирается GC. Политика отказа управляемого аллокатора не меняется.

## Object storage and prototype relocation (#1027)

The graph copier now allocates unpublished rooted user-storage shells and walks
all actual prototype and cached-topology edges, including lexical lookup storage.
The language-visible inheritance prefix remains distinct from lexical fallback.
The second pass connects mapped parent edges and cached lookup order exactly,
without recursive sorting, then restores stable fields in their original order.
Selected and hidden same-key cells, their constant/access modifiers, declaration
file and binding IDs, pending initialization, inherited shadowing, and internal
lexical-view flags are preserved. Self fields and cycles are reconstructed from
the same identity table. A `ByteArray` with extra fields retains its independent
native payload as well as the complete user storage. No user initializer,
method, clone hook, or overloaded operator is called.

Each source access domain maps to a distinct destination domain; equality between
shared domain references is retained. The parent's default module maps to the
child's default module, the immutable built-in module and type prototypes are
shared, and process-specific built-in lookup/Process prototype map to the child
instances. A loaded module matches its counterpart by exact retained immutable
image identity, never name, path, or an old wrapper address. A standalone caller
may supply borrowed source/target images to map their declaration units only when
they have that same identity. Unknown declaration owners receive fresh distinct
identities, not accidental privileges. Absent child bytecode declaration units
are staged and installed only after the final positional root succeeds. On
cancellation, including after links are wired, staged metadata and partial graph
are released; no source cells, domains, module owners or managed pointers remain.
Failed file scopes, function values and remaining native payload types are still
rejected at this intermediate stage. Function proof and method relocation follow
in #1028, remaining resource handling in #1029.

## Перенос хранилищ объектов и прототипов (#1027)

Обход создаёт закрытые для исполнения заготовки пользовательских хранилищ,
защищённые корнями GC, и посещает реальные прототипы, включая лексические
хранилища и кэшированный порядок поиска. Видимая в языке часть наследования
остаётся отдельной от лексического fallback. Второй проход связывает уже
сопоставленные прототипы и восстанавливает точный порядок поиска без рекурсивной
сортировки, затем переносит ячейки полей в исходном порядке. Сохраняются выбранные
и скрытые одноимённые поля, константность, видимость, файл и идентификатор
объявления, ожидание инициализации, затенение наследуемых свойств и признак
внутреннего лексического представления. Самоссылки и циклы восстанавливаются по
той же таблице соответствия. `ByteArray` с дополнительными полями сохраняет как
собственный независимый байтовый буфер, так и всё пользовательское хранилище.
Пользовательские init, методы, clone и переопределённые операторы не вызываются.

Каждый исходный домен доступа получает отдельный дочерний домен, равенство
общих ссылок на домен сохраняется. Модуль по умолчанию родителя сопоставляется
модулю по умолчанию ребёнка; неизменяемый встроенный модуль и прототипы типов
общие, process-bound lookup и прототип Process заменяются дочерними экземплярами.
Загруженные модули сопоставляются только по точной идентичности удержанного
неизменяемого образа, а не имени, пути или адресу старой обёртки. Для standalone
можно передать заимствованные на время обхода исходный и дочерний образы:
единицы объявлений сопоставляются только при совпадении этого идентификатора.
Неизвестные владельцы объявлений получают отдельные новые идентичности, не
присваивающие чужих прав. Отсутствующая единица объявлений дочерней обёртки
устанавливается только после успешной публикации итогового корня аргументов.
Отмена, в том числе после построения рёбер, освобождает временную метаинформацию
и частичный граф; исходные ячейки, домены, владельцы модулей и управляемые
указатели не удерживаются. На текущем промежуточном этапе отказ сохраняется для
хранилищ файлов с ошибкой инициализации, функций и остальных нативных payload.
Доказательство и перенос методов относятся к #1028, оставшиеся ресурсы к #1029.

## Retained standalone callable image registry (#1270)

A cold VM may own additional standalone image leases independent of its direct
entry image. Preparing a detached lease retains only immutable bytes and native
library descriptors and creates a fresh module identity; attaching it to the
cold VM transfers ownership once. Duplicate exact image identities and packaged
module instructions are rejected without changing the registry. A detached
candidate can be discarded on refusal. No parent wrapper, closure or managed
reference is retained. Argument metadata can map a source module and declaration
unit to the corresponding child's retained image, rather than accidentally grant
rights in the unrelated direct-entry module.

Frame dispatch resolves the current module identity to its exact code wrapper on
call, return, worker execution and exception unwind. Each additional image owns a
separate descriptor-indexed string cache visited by GC, so matching numeric
indices in different images cannot share values. Cache references are released
before the managed heap and immutable/native leases after it. The entry's
existing cache and REPL semantics are unchanged. Native descriptors use the
retained wrapper; diagnostic traces resolve retained images by their distinct
module identities and checked location tables. Standalone wire images do not
encode filenames: diagnostics label the retained image explicitly, not the
unrelated entry path. Public process creation and argument-function reconstruction
remain separate tasks.

## Удержание отдельных standalone-образов (#1270)

Холодная VM может владеть дополнительными standalone-образами независимо от
образа прямого входа. Подготовка отдельного кандидата удерживает только
неизменяемые байты и дескрипторы нативных библиотек, создаёт новую идентичность
модуля. Присоединение к холодной VM передаёт владение один раз. Повторная точная
идентичность образа и инструкции пакетных модулей отвергаются без изменения
реестра. Отвергнутый кандидат можно освободить. Родительские обёртки, замыкания
и управляемые ссылки не сохраняются. Метаинформация передаваемых аргументов
сопоставляет модуль и единицу объявлений с соответствующим удержанным образом
ребёнка, а не с посторонним модулем прямого входа.

Диспетчеризация кадра определяет обёртку кода по точной идентичности текущего
модуля при вызове, возврате, работе треда и раскрутке исключения. Каждый
дополнительный образ имеет собственный кэш строк по индексам дескрипторов,
участвующий в GC: одинаковые числовые индексы разных образов не пересекаются.
Ссылки кэшей снимаются до уничтожения кучи, неизменяемые и нативные ресурсы
освобождаются после неё. Кэш прямого входа и прежняя семантика REPL сохраняются.
Нативные дескрипторы берутся из удержанной обёртки; диагностический стек
получает точные координаты по конкретному образу. Standalone wire-формат не
содержит имени исходного файла, поэтому используется явная метка удержанного
образа, а не ошибочный путь прямого входа. Публичное создание процесса и
восстановление функций из графа аргументов остаются отдельными задачами.

## Independent cold module graphs (#1272)

A standalone VM may retain an independently validated module graph before
launch. Attachment uses only an immutable graph lease; it builds new file
wrappers, scopes, imports, caches, and resource views in the destination heap.
It does not set or replace the direct-entry module, startup path, or directory.
Exact graph/image duplication is rejected; independently validated graphs with
the same names and versions retain distinct module and access identities.
Native preparation is separate and occurs on admission, for the actual declaring
module and function when required. No constructor or file initializer is run by
attachment. The ordinary frame and diagnostic dispatch resolve modules by the
VM-local identity, so a standalone entry may call a retained module even after
all source archives and the originating VM are gone.

Attachment publishes only after all graph bindings succeed. Rollback detaches
only newly prepended file sets from the tracing roots, releases their references,
collects unreachable partial storage, then releases the wrapper and image bytes.
Existing graph roots and launch metadata remain unchanged. Attached snapshots
belong to the VM and cannot be independently freed; managed objects and module
wrappers are released before the attached graph's native loader and immutable
lease. A cold child can be abandoned without loading native payloads, executing
initializers, or retaining mutable parent state.

## Независимые холодные графы модулей (#1272)

Standalone VM может удерживать независимо проверенный граф модулей до запуска.
Присоединяется только неизменяемый lease графа; в дочерней куче создаются новые
файловые обёртки, хранилища, импорты, кэши и представления ресурсов. Модуль прямого
входа, исходный путь запуска и каталог не устанавливаются и не меняются.
Точное дублирование графа/образа отвергается; независимо проверенные графы с
одинаковыми именами и версиями сохраняют разные идентичности модулей и доступа.
Нативная подготовка отделена и происходит при допуске исполнения; required
проверяет фактический объявляющий модуль и функцию. Присоединение не исполняет
конструкторы или файловые инициализаторы. Обычная диспетчеризация кадров и
диагностика используют VM-local идентичность модуля, поэтому standalone вход
может вызывать удержанный модуль после уничтожения родителя и архивов.

Присоединение публикуется только после успешной установки всех связей графа.
Откат отсоединяет от корней GC только новые файловые наборы, снимает их ссылки,
собирает недостижимые частичные хранилища, затем освобождает обёртки и образы.
Имеющиеся корни графов и данные запуска не меняются. Присоединённые снимки
принадлежат VM и не освобождаются отдельно: сначала уничтожаются управляемые
объекты и файловые обёртки, затем нативный загрузчик и неизменяемый lease.
Холодного ребёнка можно отменить без загрузки нативных payload, исполнения
инициализаторов и удержания мутабельных данных родителя.

## Proven functions in the argument graph (#1274)

Iterative source-only preflight examines every reachable argument, element,
prototype/storage edge and field key/value. Every dynamic function requires
positive proof on its exact immutable body, including unused inherited methods.
Immutable built-in functions have no parent heap owner. Reserved invocation-local
`this` is not a parent capture; shadowed built-ins, lexical captures and unknown
dynamic names still fail the proof.

Before allocating object shells, preflight establishes all callable image and
module correspondences. Standalone extra images and independently attached
module graphs are reused by exact identity; the resulting module/domain mapping
is independent of argument order. One child shell per distinct function uses
checked immutable body and parameter descriptors. Its closure is independently
copied storage if reachable (including a transfer view's storage), otherwise a
fresh child context or corresponding module file scope. Only mapped access-domain
grants survive; no parent capture cells or lexical pointers are retained.

Native loader preparation for attached graphs occurs at explicit child admission,
not capture; required still controls the selected entry, not every unused proven
method in dependency-like graphs. Failure/cancellation releases partial roots and
cycles before rolling back newly attached code/graph leases. The same mechanism
supports both entry forms; retained functions survive parent and archive removal.

## Доказанные функции в графе аргументов (#1274)

Итеративный предварительный обход посещает достижимые аргументы, элементы,
прототипы, хранилища, ключи и значения полей. Каждая динамическая функция, даже
неиспользуемый унаследованный метод, требует положительного доказательства на
точном неизменяемом образе тела. Встроенные неизменяемые функции не принадлежат
родительской куче. Зарезервированное локальное для вызова `this` не является
захватом; затенённые встроенные имена, лексические захваты и неизвестные
динамические имена по-прежнему не проходят доказательство.

Перед выделением заготовок устанавливаются соответствия образов и модулей всех
доказанных функций. Дополнительные standalone-образы и присоединённые графы
переиспользуются по точной идентичности; сопоставление модулей и доменов не
зависит от порядка аргументов. Единственная дочерняя заготовка каждой функции
использует проверенный дескриптор тела и параметров. Замыкание связывается с
независимо скопированным достижимым хранилищем (включая хранилище за view) или
новым дочерним контекстом/хранилищем файла модуля. Переносятся только
сопоставленные разрешения доменов; ячейки захватов и лексические ссылки родителя
не сохраняются.

Native-подготовка присоединённых графов выполняется при допуске ребёнка, а не
при копировании; required относится к выбранной точке входа, а не ко всем
неиспользуемым доказанным методам зависимостей. При ошибке или отмене сначала
освобождаются корни и циклы частичного графа, затем откатываются новые lease
кода и графов. Механизм един для обеих форм входа; функции ребёнка переживают
уничтожение родителя и удаление архивов.


## Complete transfer policy and native owner refusal (#1029)

Every current object-model type has an explicit structural transfer policy.
Immutable static singleton namespaces (including Exceptions), prototypes and
built-in functions can be shared; the per-VM builtins namespace and Process
prototype map to child counterparts, never to parent state. A concrete Process
handle, failed module scope, or unknown native owner is not portable. Scalars
retain their value, arrays retain their graph identity and mutability flags,
ordinary storage retains all fields and prototypes; StringBuilder and ByteArray
payloads are copied rather than shared. Dynamic functions still require positive
proof on their exact immutable bodies, even in unused methods.

A ByteArray-backed stream has no external handle. It is reconstructed with its
own cursor and the corresponding copied array, including closed state, shared
backing storage and cycles. Its managed encoded view similarly gets a fresh gate,
copied encoding, pending CR/LF state and line ending, and the corresponding copied
stream; it never retains the parent's native synchronization state. Closing or
mutating a copied view affects only the child's graph.

Native file streams, standard streams, module-resource streams and their native
encoded views are rejected, even when closed, because their ownership/control
and lifecycle cannot be reconstructed as managed graph data. No native handle
is read, leased, closed or invoked by transfer. Standard stream redirection is a
separate operation. A prohibited edge anywhere in the graph (including prototypes,
hidden fields and cycles) aborts argument capture before child execution; the
destination roots, partial objects and newly retained images/graph attachments are
rolled back. The source's contents, file cursor and open state are untouched.

## Политика переноса объектов и отказ для внешних ресурсов (#1029)

Каждый существующий тип модели имеет явную политику структурного переноса.
Неизменяемые статические пространства имён (включая Exceptions), прототипы и
встроенные функции можно переиспользовать. Пространство встроенных имён и
прототип Process конкретной VM сопоставляются с дочерними экземплярами, а не
с родительским состоянием. Конкретный дескриптор Process, неуспешно
инициализированное хранилище модуля и неизвестный нативный владелец не
переносятся. Скалярные значения сохраняют содержимое, массивы — идентичность
и признаки изменяемости, обычные хранилища — все ячейки и прототипы. Собственные
данные StringBuilder и ByteArray копируются. Для динамической функции, включая
неиспользуемый метод, по-прежнему обязательно доказательство на точном теле.

Стрим над ByteArray не владеет внешним дескриптором: он воссоздаётся со своей
позицией и соответствующим скопированным массивом. Сохраняются закрытое
состояние, общие хранилища и циклы. Управляемое кодирующее представление
получает новый mutex, копию кодировки, состояния CR/LF и окончания строки,
а также соответствующий скопированный стрим. Закрытие или изменение копии
влияет только на дочерний граф.

Нативные файловые, стандартные, ресурсные стримы модулей и их нативные
кодирующие представления отклоняются даже после закрытия: их ownership и
жизненный цикл нельзя восстановить как управляемый граф. Копирование не
читает, не захватывает и не закрывает реальный дескриптор. Перенаправление
стандартных стримов — отдельная операция. Запрещённое ребро на любой глубине,
в том числе в прототипах, скрытых полях и циклах, прерывает захват до запуска
ребёнка. Временные корни, частичные объекты и новые lease образов/графов
освобождаются. Содержимое исходного графа, позиция и открытость файла
остаются прежними.

## One argument snapshot for both child entry forms (#1030)

A successful cold capture publishes the very same read-only positional array
as the child VM's `Process.current().arguments`. It is installed in the
already GC-traced process slot before the temporary construction root is
released. A failed capture leaves the slot empty, and even a successful
zero-argument capture cannot be repeated. The ordinary positional graph
copier remains separate for callers that do not publish launch arguments.

The function entry consumes the array's existing element references. Named
parameters and the ordinary local `arguments` array refer to those same
objects; local `arguments` keeps its existing per-call meaning and read-only
container. There is no entry object in the array, string conversion, or
second graph copy. Trusted direct-entry callers that already hold
child-owned values publish a read-only outer array without copying
their managed values. The same capture helper is available for a prepared
file-entry VM; the source's top-level code and its workers see exactly that
array via `Process.current()`. The prototype `Process.arguments` is still a
distinct empty immutable array. The existing command-line script argument
contract is unchanged.

All nested alias relationships survive forced GC before first use. Normal
return with joined or unjoined workers preserves mutations in the child's
graph while leaving the parent's original graph unchanged; completion of
all workers yields code zero.

## Единый снимок аргументов для обеих точек входа (#1030)

Успешный холодный захват публикует тот же неизменяемый позиционный массив
как `Process.current().arguments` дочерней VM. Массив устанавливается в
уже трассируемый GC слот процесса до снятия временного корня построения.
Ошибка оставляет слот пустым; даже успешный захват нуля аргументов нельзя
повторить. Обычный копировщик графа остаётся самостоятельным для тех
внутренних вызовов, которые не публикуют аргументы запуска.

Функция получает существующие ссылки элементов массива. Именованные
параметры и локальный `arguments` содержат те же объекты, сохраняя
отдельный неизменяемый контейнер и прежний смысл аргументов вызова.
Точка входа не включается в массив, строки не конструируются вместо
исходных типов, повторного копирования графа нет. Внутренний прямой вызов
с уже дочерними значениями создаёт только неизменяемый внешний массив.
Тот же helper захвата используется для подготовленной VM с файловой точкой
входа: скрипт и его треды получают этот массив через `Process.current()`.
Прототип `Process.arguments` остаётся отдельным пустым неизменяемым массивом.
Контракт аргументов командной строки не изменён.

Вложенные общие ссылки переживают принудительный GC до первого обращения.
Штатный возврат, в том числе с тредами без явного join, сохраняет изменения
в дочернем графе, не затрагивая исходный граф родителя; завершение всех
тредов даёт код ноль.

## Deferred source-file entry (#1031)

A cold filename entry owns only a validated nonempty UTF-8 path spelling and
the same independent VM that already owns its copied argument graph. It does
not open the file, resolve symlinks, parse, compile, bind imports, or initialize
any code during creation. Cancellation at any preparation stage destroys that
cold VM. A relative filename is resolved at admission using the normal source
loader's host working directory; there is no per-VM working-directory option
yet. A file changed or created after preparation is read at start.

Admission consumes the cold entry once. The ordinary source discovery,
include/import resolution, native-policy-aware compilation and validated
module graph are used at that time, not a reduced interpreter-only compiler.
The graph is attached to the existing child, without replacing its heap,
registration, standard channels, copied arguments or retained callable images.
Its root module/file and canonical source path establish direct-entry context:
`__main__` is true only for that entry, `__dir__` names its canonical directory;
include/import initializers retain their restricted exit context (#217).

Read, syntax, compilation, validation and native startup failures emit a
diagnostic through the selected child's stderr, even before the first VM
instruction; the result is code 1, not an exception in the parent. Diagnostic
writes do not fall back to the host's stderr on an unavailable configured
sink, and do not change stdout's console line state. Lazy native warnings use
an unmanaged queue until outside loader locks. File-source execution uses the
ordinary VM-local exit path; normal return and quick startup failures can
complete even before the host observes its asynchronous start. Cross-VM
stream redirection, public creation/start and execution exception/trace
routing remain separate checklist tasks.

## Отложенная файловая точка входа (#1031)

Холодная файловая точка входа владеет только проверенным непустым именем
в UTF-8 и той же независимой VM, которая уже владеет скопированным графом
аргументов. При создании файл не открывается, ссылки не разрешаются,
синтаксический анализ, компиляция, связывание импортов и инициализация кода
не выполняются. Отмена на любой стадии уничтожает холодную VM. Относительное
имя разрешается при допуске стандартным загрузчиком из рабочего каталога ОС;
отдельная настройка рабочего каталога VM пока не предусмотрена. Файл,
изменённый или созданный после подготовки, считывается при запуске.

Допуск однократно потребляет холодную точку входа. В этот момент используются
обычный поиск исходников и include/import, компиляция с выбранной
native-политикой и валидация графа модулей, а не упрощённый компилятор.
Граф присоединяется к прежней дочерней VM без замены её кучи, регистрации,
стандартных каналов, скопированных аргументов и удержанных образов функций.
Корневой модуль/файл и канонический путь задают контекст прямого входа:
`__main__` истинен только для него, `__dir__` содержит канонический каталог;
инициализаторы include/import сохраняют ограничение выхода (#217).

Ошибка чтения, синтаксиса, компиляции, валидации или подготовки native-кода
выводится через выбранный stderr ребёнка, даже до первой инструкции VM;
результат — код 1, не исключение в родителе. При недоступном настроенном
стриме вывод не перенаправляется в stderr ОС и не меняет состояние строки
консольного stdout. Предупреждения ленивого native-загрузчика накапливаются
в неуправляемой очереди и доставляются вне его блокировок. Файловый запуск
использует обычный локальный exit; штатное завершение и быстрый отказ
могут случиться до того, как хост увидит асинхронный запуск. Межпроцессное
перенаправление стримов, публичные create/start и маршрутизация исключений
и трасс исполнения остаются отдельными пунктами чек-листа.

## Public cold Process.create (#1032)

Only the actual per-VM Process prototype is a valid receiver of the builtin
`create`. Detached calls and calls on current/created/derived receivers yield
`INVALID_OPERATION`. A missing or invalid entry, empty filename, embedded NUL,
unproven actual function or prohibited argument edge yields
`INVALID_ARGUMENT`. Compile-time protection for proven builtin calls and
ordinary user-defined methods is unchanged.

Creation is one parent-locked transaction: choose the function's exact
defining immutable image or save a filename, prepare an independent cold VM,
copy one positional graph, then publish a parent-owned managed handle. Its
direct prototype is Process, it is distinct from Process.current(), and it
owns its cold runtime and native CREATED completion record. It exposes no
child-managed references; creation itself does not launch. In particular its inherited
arguments array is the parent's empty Process prototype array, not the child's
copied Process.current().arguments. No execution, registry reservation, or
observer notification takes place at creation.

A function from a module dependency or retained standalone origin keeps
that exact origin, with independent child scopes and access identities.
A function's launch directory is copied from the current host VM, or the
canonical working directory for a session without launch context.

### Exact REPL function provenance (#1286)

The REPL appends to its session code and relinks an immutable image for each
line. A positively proven standalone FUNC retains its exact defining image
through an owned function-object lease, not a reference to a subsequently
replaced runtime wrapper. Ordinary REPL calls continue dispatching against the
append-only current image. Cold creation, however, revalidates the retained
image allocation identity, exact body record, parameters, file and positive
FUNC proof. No session-wide fallback accepts a merely same-numbered body.
A direct/indirect lexical capture, changed or missing proof, lost lease or
missing packaged module graph is still rejected. Ordinary noninteractive
processes do not retain these REPL-specific leases.

Multiple previous-line callable arguments can belong to distinct immutable
images even though their parent REPL module identity is the same. Each
argument's child code and access identity are resolved independently. The
entry's exact image correspondence cannot be overwritten by an argument from
another image, and the default metadata correspondence is tied only to its
matching source image. A function's lease shares immutable bytes/native
descriptors, not parent declarations, access identities or managed references;
it is freed with that live function (including cyclic collection). It does
not keep all historical session images alive after the last corresponding
function disappears.

For example, in an interactive session:

```goat
var f=func(x){return x+1;};
var saved=f;
f=func(x){return x+100;};
var cold=Process.create(saved,5);
println(cold.instanceOf(Process)); // true, no function execution
println(saved(5)); // 6
println(f(5)); // 105
```

Tests inspect the exact retained child image and argument graph, run its first
call after parent and host wrappers are destroyed, reject coincident function
IDs in a distinct image, missing graph registration and forged restored proof
without a lease, and exercise ordinary REPL calls, GC and captures.

A last ordinary reference, cyclic-GC sweep, or parent teardown destroys an
unstarted handle's independent cold runtime and completion owner exactly once,
without executing user code or publishing a fictitious completion. No traced
edge enters the foreign heap; default stream and observer settings stay absent
until their later tasks. Because public runtime create uses the same verified
compiler/loader as the CLI, the static core/validation libraries explicitly
link as a pair for every core consumer, not just for CLI hosts.

## Публичный холодный Process.create (#1032)

Только настоящий прототип Process этой VM является допустимым получателем
встроенного `create`. Отвязанный вызов, вызов на текущем, созданном или
производном объекте дают `INVALID_OPERATION`. Отсутствующая или неверная
точка входа, пустой путь, NUL в строке, недоказанная фактическая функция
или запрещённое ребро графа аргументов дают `INVALID_ARGUMENT`. Статическая
проверка доказанного встроенного вызова и обычные пользовательские методы не
изменяются.

Создание — одна транзакция под lock родителя: выбрать точный неизменяемый
образ функции либо сохранить имя файла, подготовить независимую холодную VM,
скопировать единый позиционный граф и лишь затем опубликовать управляемый
дескриптор в родительской куче. Его непосредственный прототип — Process,
он отличен от Process.current() и владеет холодной VM и нативной записью
завершения в состоянии CREATED. Дочерних управляемых ссылок он не выдаёт,
создание само по себе не запускает ребёнка. В частности, наследуемый массив arguments — пустой
массив прототипа Process родителя, а не дочерний Process.current().arguments.
Исполнение, резервирование в реестре и уведомления при создании не происходят.

Функция зависимости или удержанного standalone-образа сохраняет точное
происхождение с независимыми scope и доменами доступа ребёнка. Каталог запуска
функции копируется из текущей VM, а для сессии без контекста запуска
используется канонический рабочий каталог.

### Точное происхождение функции REPL (#1286)

REPL дописывает код сессии и пересобирает неизменяемый образ для каждой
строки. Standalone-функция с положительным доказательством удерживает
именно определивший её образ собственной арендой объекта функции, а не
ссылкой на позже освобождённую рабочую обёртку. Обычный вызов REPL по-прежнему
использует накопленный текущий код. При холодном создании повторно проверяются
точная идентичность выделения образа, запись тела, параметры, файл и
положительное доказательство FUNC. Нет общего fallback по совпадению
числовых индексов. Прямой/косвенный захват, изменённое или отсутствующее
доказательство, утрата аренды или графа пакетного модуля отвергаются.
Обычные неинтерактивные процессы не удерживают специальные REPL-аренды.

Несколько аргументов-функций из разных строк могут иметь разные точные
образы при одинаковой идентичности модуля родительской сессии. Код и
идентичность доступа каждой копии в ребёнке определяются независимо.
Соответствие образа входа нельзя переписать при обходе аргумента из другого
образа; соответствие метаданных по умолчанию привязано только к совпавшему
исходному образу. Аренда функции разделяет неизменяемые байты и нативные
дескрипторы, но не объявления, идентичности доступа или управляемые ссылки
родителя. Она освобождается вместе с функцией, в том числе при сборке циклов,
а не удерживает все исторические снимки сессии после исчезновения функций.

Пример в REPL:

```goat
var f=func(x){return x+1;};
var saved=f;
f=func(x){return x+100;};
var cold=Process.create(saved,5);
println(cold.instanceOf(Process)); // true, выполнения функции ещё нет
println(saved(5)); // 6
println(f(5)); // 105
```

Тесты проверяют точный образ ребёнка и граф аргументов, первый вызов после
уничтожения родителя и рабочих обёрток, отказ при совпадении ID функций в
чужом образе, утраченном графе и восстановлении числового proof без аренды,
обычные вызовы REPL, GC и захваты.

Последняя обычная ссылка, сборка недостижимого цикла либо уничтожение родителя
освобождают независимую холодную VM и её запись завершения однократно, без
вызова пользовательского кода и фиктивного события завершения. Трассировка не
входит в чужую кучу; настройки стримов и наблюдателя отсутствуют до следующих
задач. Публичный create использует общий проверенный загрузчик/компилятор,
поэтому статические библиотеки core/validation явно связываются парой для
всех потребителей core, не только CLI.

## Asynchronous public child.start (#1033)

A created handle in its owning VM accepts exactly one successful zero-argument
`start()`. The returned value is the same handle. A detached method, the
Process prototype/current object, a handle in another VM, a repeat after
successful admission, and a call during a dynamic included/imported
initializer raise INVALID_OPERATION. An extra argument on an otherwise valid
cold receiver raises INVALID_ARGUMENT. No wait/stop/observer or stream setter
is introduced by this step.

One parent model lock linearizes reservation, validation and snapshot freeze,
registration and OS thread creation. The native completion and registry
reserve before launch; a separate executor is gated until both commit.
Validation or OS launch failure rolls both reservations back without taking
the cold VM or publishing completion, allowing retry. Future stream/onExit
setters and checks share this locked boundary. Only an owned native execution
mode is inherited, never parent callback or loader storage.

After commit the executor owns the cold VM, immutable leases, independent
runtime and a retained completion reference. It attaches its registration
before either function or deferred-file execution and can finish before
the caller returns. Dropping the handle, collecting the parent heap or
destroying the original code image cannot cancel or block the admitted
child. The host registry keeps the interpreter alive until descendants
complete; only the initial VM determines the CLI exit status. Completion
is published after teardown; the last heap-owned registration is freed
under the registry lock before the host sees quiescence. The host-wide
allocation check runs after quiescence. The existing explicit-exit exemption
for the initial VM is unchanged; a child adds an exemption only if an actual
dispatched output-flush lane may still own native state. Ordinary completion
does not skip this check.

## Асинхронный публичный child.start (#1033)

Созданный дескриптор в своей VM допускает ровно один успешный вызов
`start()` без аргументов. Возвращается тот же дескриптор. Отвязанный метод,
прототип Process, текущий процесс, чужой дескриптор, повторный запуск и
вызов из динамического инициализатора include/import дают INVALID_OPERATION.
Лишний аргумент при допустимом холодном получателе даёт INVALID_ARGUMENT.
Методы ожидания, остановки, обработчики и настройки стримов не добавляются.

Одна модельная блокировка родителя линеаризует резервирование, проверку и
фиксацию настроек, регистрацию и создание треда ОС. Запись завершения и
реестр резервируются до запуска; отдельный executor ждёт подтверждения
обоих резервирований. Отказ проверки или ОС откатывает оба, не отбирая
холодную VM и не публикуя завершение; повтор разрешён. Будущие настройки
стримов и onExit используют ту же границу. Наследуется собственное значение
режима native, а не ссылки на callback или загрузчик родителя.

После подтверждения executor владеет холодной VM, неизменяемыми образами,
независимым runtime и ссылкой на запись завершения. Регистрация подключается
до исполнения функции либо отложенного файла. Ребёнок может завершиться
ещё до возврата start. Освобождение дескриптора, сборка родительской кучи и
уничтожение исходного wrapper не останавливают ребёнка и не ждут его.
Реестр удерживает интерпретатор до завершения потомков; код CLI определяется
только исходной VM. Завершение публикуется после освобождения VM; последняя
нативная регистрация освобождается под lock реестра до наблюдения
опустошения. Проверка общего счётчика памяти выполняется после этого.
Прежнее исключение при явном exit исходной VM не меняется. Для ребёнка
исключение появляется только при действительно отложенном нативном flush;
обычный выход не пропускает проверку.

## Public child.wait and exitCode (#1034)

A created child exposes a read-only `exitCode` property: null before native
completion publication, then an immutable integer from 0 to 255. No reference
to the child's heap is needed. The normal small-integer cache is unchanged;
exit codes 128–255 use a separate static immutable array, not a managed edge
from the parent handle. Property writes are rejected.

`child.wait()` accepts no explicit arguments and reads the same permanent
completion record. Before start, on the wrong receiver, or during a dynamic
include/import initializer it raises INVALID_OPERATION; extra arguments on an
otherwise valid started receiver raise INVALID_ARGUMENT. The fast path reads
a published result immediately. A pending result uses the existing reviewed
CALL wait boundary: the native waiter owns a completion reference, publishes
the CALL roots for GC, and releases the parent model lock. Other threads
continue, and parent exit cancels only this waiter and unlinks its native
stop hook. No child stop or observer notification is initiated. Every waiter,
including late waiters, observes the same code after actual VM teardown and
all its own thread completions. Independently started descendants do not
delay that VM's result; they stay registered in the host. A real CLI watchdog
observes a marker created after the immediate child's wait, before allowing
the independent file-entry grandchild to finish via a second filesystem
signal. Timeout detects a hang; it does not order the events.

## Публичные child.wait и exitCode (#1034)

Созданный ребёнок предоставляет свойство `exitCode` только для чтения:
null до публикации нативной записи завершения, затем неизменяемое целое
от 0 до 255. Ссылок в кучу ребёнка не требуется. Обычный кэш малых целых
не изменён; для кодов 128–255 используется отдельный статический массив,
а не управляемое ребро дескриптора. Запись в свойство отклоняется.

`child.wait()` не принимает аргументов и читает ту же постоянную запись.
До старта, при неверном получателе и в динамическом инициализаторе include
или import возникает INVALID_OPERATION; лишний аргумент у допустимого
запущенного получателя даёт INVALID_ARGUMENT. Уже опубликованный код
возвращается немедленно. Для незавершённого процесса используется
существующая проверенная граница CALL: нативный ticket удерживает запись
завершения, корни CALL публикуются для GC, lock родительской VM освобождается.
Другие треды продолжают работу; exit родителя отменяет лишь его ожидающий
тред и удаляет stop hook, не останавливая ребёнка и не инициируя уведомление.
Все ожидающие, в том числе поздние, получают один код после уничтожения VM
и завершения всех её собственных тредов. Независимые дочерние процессы
не задерживают этот результат: их регистрации остаются у хоста. В реальном
CLI тесте watchdog наблюдает marker после wait непосредственного ребёнка
и только затем создаёт отдельный файловый сигнал, разрешающий завершение
независимого потомка. Тайм-аут обнаруживает зависание, а не задаёт порядок.

## Native terminal control and asynchronous notification (#1296)

This is the internal foundation for the later public stop method; it does not
add that method. A successful start now shares a refcounted native
`process_control_t` between the parent handle and the independent executor.
The control retains the completion record and borrows the target VM only
until the executor joins the notifier and detaches it. No reference to
parent-managed storage is kept by either native lane.

A cold create still launches no thread. Both the prearmed joinable stop
notifier and the independent main executor are prepared within start's
existing completion/registry reservation. Refusal of either OS launch
cancels the idle notifier if necessary, rolls back both reservations, and
leaves the same cold VM in CREATED with no observer delivery. After
successful main-thread creation, the launcher commits and attaches the
uniquely owned idle VM's registry membership, admits its control, then
publishes RUNNING, transfers ownership and opens the worker gate. Thus a
stop accepted before the first instruction cannot race into an unregistered
VM or turn legitimate admission into an invariant failure.

All admitted child terminal choices use one completion claim. A successful
external stop claims PROCESS_STOPPED with the exact unsigned byte code,
publishes the target's existing atomic stop status and signals its native
notification lane before returning. It neither takes the target model lock
nor calls its wait hooks, runs I/O, joins a thread, or waits for cleanup.
The notifier releases the control mutex before taking the model lock,
then signals the existing wait hooks and quarantine predicate. Explicit
exit similarly claims PROCESS_EXPLICIT_EXIT before its existing synchronous
VM-local notification/flush path. Ordinary success or failure claims a
fallback outcome at the executor's execution-result boundary if no earlier
choice won. All later requests observe the first outcome, even if the
runner's local return value differed or the target has already been freed.
The initial VM and ordinary direct host stop keep their existing synchronous
notification semantics.

The control mutex may be taken under a model lock; it is never retained
while acquiring a model lock, joining, or destroying. The executor closes
and joins the notifier outside both locks, then detaches the target borrow
and takes the sole finish ticket. It tears down the independent VM and all
its roots/leases before publishing completion once and retiring registration.
Holding or dropping the parent handle cannot block that teardown. The
already-published result remains readable by late waiters, while
`exitCode` is null during FINISHING.

Controlled tests hold the target lock across acceptance and verify the
caller returns first; they release real wait hooks and quarantine gates,
exercise stop before any file instruction (an observable marker remains
absent), refuse notifier/main launch and retry the same cold handle, destroy
the parent before completion, and order normal/error/explicit/stop winners.
The real legacy native adapter late success/error and module-native parked
provider success/error/retry are also exercised through this new control
in addition to preserving their original direct-stop tests.

## Нативный terminal control и асинхронное уведомление (#1296)

Это внутренняя основа будущего публичного stop; сам метод пока не добавлен.
После успешного start родительский дескриптор и независимый executor делят
нативный `process_control_t` со счётчиком ссылок. Он удерживает запись
завершения и заимствует VM только до join уведомителя и detach у executor.
Ни один нативный тред не удерживает управляемые объекты родителя.

Холодное create по-прежнему не запускает треды. Подготовленный joinable
уведомитель остановки и отдельный главный executor создаются внутри
имеющейся транзакции резервирования start. Отказ любого запуска ОС при
необходимости отменяет ещё бездействующий уведомитель, откатывает оба
резервирования, оставляет ту же холодную VM в CREATED и не доставляет
уведомление. После успешного создания главного треда подтверждается и
подключается регистрация ещё бездействующей VM, допускается control, затем
публикуется RUNNING, передаётся владение и открывается gate. Поэтому stop,
принятый до первой инструкции, не сталкивается с незарегистрированной VM
и не превращается в ошибку инварианта.

Все терминальные исходы допущенного ребёнка используют единственный claim
записи завершения. Успешный внешний stop выбирает PROCESS_STOPPED с точным
байтовым кодом, публикует имеющийся атомарный stop status VM и сигнализирует
нативному уведомителю до возврата. Он не захватывает model lock ребёнка,
не вызывает wait hooks, не выполняет I/O или join и не ждёт очистки.
Уведомитель освобождает control mutex до захвата model lock, затем
сигнализирует действующим hooks ожидания и предикату карантина. Явный exit
аналогично выбирает PROCESS_EXPLICIT_EXIT до своей существующей синхронной
VM-local процедуры уведомления/flush. Нормальный исход или ошибка выбираются
на границе возврата исполнения, если прежде никто не победил. Все
последующие запросы сохраняют первый результат, даже если локальный
статус runner другой или VM уже освобождена. Исходная VM и обычный прямой
host stop сохраняют прежнюю синхронную семантику уведомления.

Control mutex можно взять под model lock; с ним никогда не захватывают
model lock, не выполняют join и не разрушают VM. Executor закрывает и
собирает нативный тред уведомления вне обеих блокировок, отзывает заимствование
VM и получает единственный finish ticket. Независимая VM со своими корнями
и образами освобождается до однократной публикации результата и выбытия
регистрации. Наличие дескриптора в родителе не блокирует очистку. Поздние
wait читают постоянный результат, а в FINISHING exitCode остаётся null.

Управляемые тесты удерживают model lock до возврата принимающего stop,
проверяют пробуждение wait hooks и карантина, принятие до первой инструкции
файла (наблюдаемый marker так и не возникает), откат отказов запуска обоих
тредов и retry той же VM, освобождение родителя до завершения, различные
порядки normal/error/exit/stop. Через новый control также проверяется реальный
legacy native adapter с поздним success/error и остановленный на нативной
границе module provider с поздним success/error/retry; прежние direct-stop
проверки сохраняются.

## Public child stop (`#1297`)

### English

`child.stop([code])` is defined on the Process prototype but accepts only the
actual created-and-started child handle in the caller's VM. A cold child, the
Process prototype, Process.current(), a derived or detached receiver, and an
initializer cannot invoke it (INVALID_OPERATION). With zero arguments the
code is 255. One argument must be an actual integer in 0..255; an extra
argument, a negative or oversized integer, real, string, or null raises
INVALID_ARGUMENT before selecting or modifying any terminal state. Zero is a
valid and independent code, not an absence of cancellation.

The method returns the very same child handle after requesting a stop. It
never waits for the target model lock, native code to return, I/O, completion,
or cleanup. The prior native control's short admission lock arbitrates the
one terminal ticket; a valid repeat while FINISHING or FINISHED is an
idempotent success returning the same handle, not a new exit-code assignment.
If normal return, an uncaught exception, or explicit exit already won, the
stop request changes nothing. A stop that won first cannot be overwritten by
a late explicit exit or native return. The target's separate native notifier
and executor retain everything they need even when the parent drops the
handle or exits.

For example:

```goat
const child = Process.create(func() { while (true) {} }).start();
child.stop(42); // returns child; does not join it
println(child.wait()); // 42, after cleanup and publication
println(child.exitCode); // 42, read-only
```

The read-only exitCode remains null until the winning outcome is published,
and all waiters receive that same code. Stop targets one VM, not its parent,
sibling, descendants, or their streams. It does not publish completion early
while a native activation still owns resources: native quarantine and
notification semantics from #1296 continue unchanged. This method does not
add completion callbacks or stream setters.

Deterministic fixtures hold the actual target model mutex in another OS
thread and gate the child executor before its first instruction; both public
stop and its native notifier are exercised, without using sleep for ordering.
Two waiters see the same code only after teardown. A separate case destroys
the parent before releasing the child's executor and verifies the retained
native record and registry. Actual CLI runs check validation, all stop codes,
the normal/exception/explicit-exit winners, a sibling and independently
gated descendant and the host's own explicit exit code. Another CLI fixture
uses required native mode for both parent and a child file, waits until the
child has executed its own specialization, then stops it. The earlier
controlled late-return tests for both native ABIs remain unchanged.

### Русский

Метод `child.stop([code])` находится в прототипе Process, но принимает только
настоящий дескриптор созданного и уже запущенного дочернего процесса в VM
вызывающего. Холодный дескриптор, Process, Process.current(), производный
объект, вызов отделённого метода и вызов во время инициализации дают
INVALID_OPERATION. Без аргументов используется код 255. Единственный аргумент
должен быть целым числом в диапазоне 0..255; дополнительные аргументы,
отрицательное число, 256 и выше, вещественное число, строка и null дают
INVALID_ARGUMENT до выбора терминального состояния. Ноль — полноценный код
остановки.

Метод возвращает тот же самый дескриптор, не ждёт лок модели дочерней VM,
возврат нативной функции, ввод-вывод, освобождение ресурсов или завершение.
Короткая блокировка нативного control выбирает единственный терминальный
результат; корректный повтор при FINISHING/FINISHED возвращает тот же
дескриптор и ничего не меняет. Если штатное завершение, необработанное
исключение или exit уже победили, stop не изменяет результат. Если победил
stop, поздние exit и нативный возврат не могут его перезаписать. Отдельный
исполнитель и notifier владеют всем необходимым, даже если родитель потерял
дескриптор или уже завершился.

exitCode остаётся null и доступен только для чтения до публикации результата
после очистки; все wait получают один код. Stop действует только на выбранную
VM: не останавливает родителя, соседей, потомков и не трогает их стримы.
Нативный карантин сохраняется до фактического возврата нативного вызова,
публикация окончания не ускоряется искусственно. Обработчики завершения и
настройки стримов реализуются отдельными задачами.

Тесты удерживают реальный лок дочерней VM в другом OS-треде и останавливают
дочерний executor до первой инструкции, используют два wait и проверяют
освобождение памяти. Отдельно уничтожается родитель после принятого stop,
до снятия барьера executor. Реальный CLI проверяет все коды, валидацию,
обычный возврат/ошибку/exit, независимого соседа и потомка по файловым
сигналам и собственный код выхода родителя. Другой CLI-тест проверяет stop
дочернего файла после исполнения своей нативной специализации в режиме
required. Прежние тесты позднего возврата обоих нативных ABI сохранены.

## Parent-local onExit registration (`#1036`)

### English

The created Process handle has a readable `onExit` setting, initially null.
While CREATED, assign a Goat function (including a closure that captures
parent variables) or null to clear it; both member and index assignment use
the same validation. Other values raise INVALID_ARGUMENT without replacing the
previous handler. Assigning after a successful start is forbidden, as the
property has become constant. The existing access checker uses a native NULL
pointer to check writability before evaluating the RHS; this check never
changes the stored handler and is distinct from assigning Goat null.

The handler is an ordinary owned edge in the parent VM. The collector visits
it and reconciles swept owned edges, including a child/closure cycle. Losing
the last cold handle releases its cold VM without executing it. A started
child without a handler needs no registration or additional GC root and its
parent handle can still be reclaimed while it runs.

During start the parent model lock serializes setting replacement and
admission. With a configured handler, the parent first allocates a registration
and a strong GC root to the original handle, using the never-reused root
serial as the completion observer's nonzero native identifier. The handle
keeps the callback reachable, so neither can disappear when the user drops
the original reference. The native completion record knows only the
identifier, not a parent managed pointer. The child executor receives no
registration, root, handle, or function from the parent heap. Both OS lane
creation failures withdraw the tentative registration and remove the root
before restoring CREATED, leaving the configured handler intact for retry.

A ready registration is claimed internally only after real terminal
publication, at most once. Its root remains until the consumer ends the
event. The parent model lock protects the list and managed references; the
native completion mutex protects publication and observer withdrawal.
Publication racing parent teardown either observes the withdrawal, or the
parent consumes and discards the published token. Parent teardown drains all
registrations and roots without invoking user code. Subscribers do not count
as active threads and cannot extend the parent's lifetime.

This stage **does not dispatch onExit**. The internal claim/finish interface
is tested with genuine normal/explicit/stop publication and exact original
identity; the next task #1037 will coordinate native completion publication
with registration of a real parent thread before waiters wake. No simulated
callback was dispatched in this stage.

Fixtures cover last assignment wins, null clearing, wrong types, member and
index assignment, post-start freeze, concurrent setting/start winner,
unreachable cyclic cold objects, a running child without a handler, strong
root retention across GC, both lane failures, completion followed by
collection, parent teardown before publication and after publication without
claim. All ownership is drained with the ordinary tracked-allocation check.

### Русский

У созданного дескриптора Process есть доступная для чтения настройка
`onExit`, изначально null. До старта допускается присвоить функцию Goat
(в том числе замыкание, захватывающее переменные родителя), заменить её или
снять через null. Присваивание по имени свойства и по индексу использует одну
проверку. Другие типы дают INVALID_ARGUMENT, не изменяя предыдущую настройку.
После успешного запуска свойство становится константой и менять его нельзя.
Внутренний NULL-указатель, которым существующая проверка доступа проверяет
возможность присваивания до вычисления правой части, не изменяет настройку и
не является присваиванием Goat null.

Функция — обычное принадлежащее ребро в родительской куче: GC обходит
замыкание и согласует счётчики при удалении циклов с дескриптором. Потеря
последней ссылки на холодный объект удаляет холодную VM без запуска. У
запущенного ребёнка без обработчика нет дополнительного корня, поэтому GC
может убрать его дескриптор до завершения дочерней VM.

При старте под локом родительской модели создаётся регистрация и сильный
GC-корень на исходный дескриптор. Никогда не переиспользуемый номер корня
служит нативным идентификатором observer в записи завершения. Обработчик
достижим через сам дескриптор; GC сохраняет оба объекта, даже когда
пользователь удалил исходную ссылку. Дочернему executor не передаётся
регистрация, корень, дескриптор или функция из родительской кучи. Отказ
любого из двух нативных запусков отменяет временную регистрацию и корень,
восстанавливая CREATED с неизменённой настройкой для следующего старта.
Замена настройки и принятие старта сериализованы локом родительской модели.

Внутренний стенд забирает только реально опубликованное событие один раз,
сохраняя корень до окончания потребителя. При прекращении родительской VM
снимаются регистрация и корень без вызова обработчика. Если публикация
успела первой, родитель забирает и отбрасывает готовый нативный идентификатор.
Подписка не является работающим тредом и не продлевает жизнь родителя.

**Вызов обработчика ещё не подключён.** #1037 согласует публикацию результата
с регистрацией настоящего родительского треда до пробуждения wait. Текущий
стенд проверяет идентичность исходного объекта и функции, реально
опубликованный результат и освобождение всех ресурсов, не имитируя запуск
пользовательского кода.

Проверены замена и снятие по имени и индексу, исключения для неверных типов,
замораживание после запуска, гонка установки со стартом, циклы холодного
объекта, GC работающего ребёнка без подписки, удержание корня при подписке,
откат обеих нативных подготовок, стоп и exit, освобождение после принятия
события, раннее завершение родителя до публикации и после неё без принятия.

## Native parent observer endpoint (`#1302`)

### English

An onExit subscription retained by a successfully started child now carries
a native endpoint capability, not a parent object, context, thread, closure,
or GC root. The parent owns one refcounted endpoint. A child's native
executor retains only the endpoint and an execution-epoch number and releases
the capability after its own real result has been published. A handle without
a callback does not create an endpoint. The endpoint owns only native
synchronization primitives; its parent pointer is borrowed, not managed.

A native borrow has two deliberately separate steps. Under the endpoint's
short mutex, check the open epoch, parent pointer and stop status, pin the
physical parent lifetime, retain the endpoint, and release the mutex. Only
then may the borrower acquire the parent model mutex. Under it, recheck the
endpoint epoch and permanent closure, actual execution, active program
threads and stop/native-failure state. A native pin is **not** permission to
execute in the parent. Refusal releases the model lock, if obtained, without
executing any user code. On every path release the model lock before reducing
the borrow count and releasing the endpoint reference.

When the last actual program thread finishes, seal the current epoch under
the model lock without waiting for borrowers. In a later REPL run a new
subscription can open a fresh, monotonically increasing epoch on that same
endpoint. A delayed child from a prior run cannot borrow that new execution.
If the parent has stopped or has no active execution, it cannot be revived
by a subscription. These checks do not count subscriptions or native pins
as program threads.

Physical parent teardown permanently closes the endpoint and removes its
parent pointer before any managed destruction. With no parent model lock
held, it waits for **already admitted native borrows** to drain. New borrows
fail; ordinary child references do not delay teardown. A borrower already
waiting for the model can obtain the lock, observe closure, release it and
drop its pin. A child can therefore finish and publish its result independently
even if the parent is gone. No endpoint can contain or dereference a freed VM.

Creation of either native synchronization primitive can fail, as can either
of the existing child launch lanes. A newly allocated, never exposed endpoint
is rolled back on that failed start, together with the child capability,
temporary native observer token, GC root and registry reservation. A later
attempt can reuse the unchanged cold configuration. An inactive native
test host starting an independent child has no live execution capability.

The actual-VM fixture parks a parent at a reviewed child wait using unique
filesystem signals, admits a native borrower while a different OS thread
holds the model lock, and releases the last parent thread before the borrower
tries model admission. It then runs a second real execution on the same VM
and rejects the stale token. Separate live parents have distinct endpoints;
a pin obtained before stop cannot enter the stopped parent. Concurrent
physical close is observed while an outstanding native pin remains, and the
borrower obtains the model lock and sees closure even while teardown waits.
Both late subscribed children publish real outcomes after parent destruction.
Fault-injection, root allocation balance and prior start/wait/stop/onExit
registration tests remain in the suite. Dispatch of the callback itself,
including registration of its ordinary program worker before publishing the
child result, belongs to #1303.

### Русский

При успешном старте ребёнка с onExit нативный executor удерживает только
endpoint родительской VM и номер эпохи её исполнения, а не объект, тред,
контекст, замыкание или GC-корень родителя. Родитель владеет одной ссылкой
на endpoint, executor освобождает свою ссылку после действительной публикации
собственного результата. Без обработчика endpoint не создаётся. В endpoint
нет управляемых объектов; указатель на родителя заимствуется под контролем
нативного протокола.

Заимствование состоит из двух отдельно проверяемых фаз. Под коротким
нативным локом проверяются открытая эпоха, указатель и stop, увеличивается
счётчик временных заимствований, удерживается endpoint и освобождается
нативный лок. Лишь затем допустимо получать лок модели родительской VM.
Под ним повторно проверяются эпоха, окончательное закрытие, наличие
исполнения и работающих тредов, отсутствие stop и нативного сбоя.
Нативное удержание ещё не является допуском к исполнению. При отказе
пользовательский код не запускается. Лок модели всегда освобождается до
уменьшения счётчика заимствований и снятия нативной ссылки.

Последний реальный тред запечатывает текущую эпоху под локом модели,
не дожидаясь уже принятых заимствований. Следующий запуск REPL может
открыть новую возрастающую эпоху на том же endpoint, но запоздавший ребёнок
из старой эпохи не может получить новую VM-активацию. Stop и отсутствие
работающих тредов исключают воскрешение родителя. Подписка и нативное
заимствование не считаются работающими тредами.

При физическом уничтожении родителя endpoint навсегда закрывается и
убирает указатель на VM до уничтожения управляемых ресурсов. Ожидание
только уже взятых временных заимствований выполняется вне лока модели и с
освобождением нативного лока на условной переменной. Обычные нативные
ссылки детей не мешают родителю завершиться. Заёмщик, уже ожидающий лок
модели, получает его, видит закрытие, освобождает лок и снимает удержание.
Ребёнок продолжает публиковать собственный результат независимо от того,
существует ли родитель.

При отказе создания нативного мьютекса/условной переменной или запуска
одного из двух нативных тредов временная подписка и её корень снимаются,
резервация реестра откатывается. Вновь созданный, ещё никому не переданный
endpoint тоже освобождается без ожидания. Настройка холодного объекта
сохраняется для повторного старта.

Стенд использует действительное ожидание дочернего процесса и файловые
сигналы вместо sleep. Нативное заимствование принимается, пока другой
OS-тред владеет локом модели; завершается последний реальный тред,
и допуск к модели по этому заимствованию отвергается. Второй настоящий
запуск той же VM открывает новую эпоху, старый токен отвергается.
Две независимые родительские VM имеют разные endpoint; удержание до stop
не разрешает вход после stop. Физическое закрытие наблюдается при ещё
удерживаемом заимствовании; ожидающий уничтожитель не мешает получению
лока модели и отказу в допуске. Два запоздавших ребёнка публикуют результаты
после уничтожения родителя. Проверены отказные пути и баланс памяти.
Реальная диспетчеризация обработчика и регистрация его треда до публикации
результата ребёнка остаются задаче #1303.


### Final host allocator diagnostics

The initial VM's explicit exit and a retired child's detached output disposer
are independent facts. Both the host allocation comparison and the final
debug allocation listing (after freeing CLI options and arguments) use the
same disposition. While an admitted native disposer may still own storage,
the host-wide counter cannot identify those live allocations as leaks. No
additional waiting or resource release is introduced. In an ordinary fully
settled termination the existing memory-leak error and detailed listing are
unchanged.

### Итоговая диагностика аллокатора хоста

Явный exit исходной VM и отложенный нативный disposer ввода-вывода
завершившейся дочерней VM — независимые признаки. Проверка счётчика
аллокаций хоста и итоговый отладочный список после освобождения параметров
CLI используют одно условие. Пока допущенный нативный disposer может
владеть памятью, общий счётчик не позволяет считать её утечкой. Новых
ожиданий и принудительного освобождения нет. При обычном завершении без
отложенных операций сообщение об утечке и подробный список сохраняются.

## Prepublication onExit dispatch (`#1303`)

### English

After the winning child outcome is fixed and the child's VM has been
destroyed, the native executor attempts a borrow of its retained parent
endpoint. A live matching epoch permits model admission. Under that parent
model lock, the executor consumes the exact numeric observer token and
matching parent registration while the native completion is still FINISHING.
This token can be claimed only once and cannot be replaced. Taking it does
not publish completion, change the winning outcome, or signal a waiter.
If there is no live parent, publication proceeds without a handler.

The ordinary worker creation machinery behind spawn is now shared by public
spawn and internal onExit admission. No synthetic caller thread exists. The
callback receives the original child handle as its one argument and is
counted as an ordinary parent program worker before its OS thread is
released. The child executor then publishes the immutable result and
broadcasts the native condition **while still holding the parent's model
lock**. Both the callback's worker bootstrap and awakened parent waiters
must acquire that lock, so neither can run before registration and real
publication. The completion mutex is released before user code, and the
child executor never joins the handler.

For example:

```goat
const child = Process.create(func() { exit(7); });
child.onExit = func(p) {
    println(p == child);
    println(p.exitCode);
    println(p.wait());
};
child.start().wait();
```

The handler prints true, 7, 7 exactly once. It is an ordinary program thread
of the parent VM; its captured variables and explicit exit have the parent's
usual meaning. A successful wait does not join it. Even if the last ordinary
user thread finishes immediately after wait returns, the counted callback
worker keeps the live execution present until its own completion. The
subscription itself never keeps a dead VM alive, and delivery requires no
explicit wait on the observed child. The callback's return value is ignored,
not kept as an inaccessible join result.

Parent stop and natural end of the last program thread discard unclaimed
executable registrations (including their GC roots). A registration already
claimed by an admitted worker is retained until that worker completes,
including ordinary exception, exit or cancellation cleanup. The stop check
inside shared worker admission is the same linearization boundary as
ordinary spawn; if a stop follows that admission, existing worker lifecycle
rules apply, and stopped user code cannot resume. A callback cannot deliver
a stale result into a later REPL execution. If the OS refuses the callback
worker's launch, the attempted worker and root are rolled back, the event is
not retried, and the child's real status is published normally. Detailed
handler exception/launch-failure diagnostics are deliberately left to #1038.

Deterministic tests hold a real callback at a separate filesystem gate until
a watchdog has observed the parent's wait return; they also prove registration
before the last ordinary thread ends. The no-wait fixture drops the only user
handle before releasing the observed child, keeps the parent alive on an
independent sibling, and verifies callback identity. A separate live-VM
fixture publishes an old execution's result while a new execution is waiting:
the old handler does not run, the new one does. Native tests check one
prepublication token, no result before publication, shared spawn admission,
actual callback cleanup on return/exception/exit/stop and launch refusal.
The required-native CLI fixture builds and runs a real module archive and
runs a legacy source image, each calling a native specialization from both
the child and the parent's observer worker. Existing Process, endpoint,
completion, and both native ABI regression suites are retained.

### Русский

После фиксации победившего результата и уничтожения дочерней VM её
нативный executor пробует временно заимствовать сохранённый endpoint
родителя. Если эпоха совпадает и родительское исполнение ещё живо, под
локом модели родителя забираются точный числовой observer token и
соответствующая регистрация, пока запись завершения находится в FINISHING.
Токен принимается только один раз, не заменяется повторно. Его принятие
не публикует результат, не меняет код и не будит wait. Если живого
родителя нет, результат публикуется без обработчика.

Общий внутренний механизм создания обычного программного треда
используется как публичным spawn, так и для допуска onExit. Никакого
фиктивного вызывающего треда нет. Обработчик получает единственный
аргумент — исходный дескриптор child; новый реальный тред родителя
учитывается до освобождения его OS-треда. Затем executor ребёнка публикует
неизменяемый результат и будит ожидающих **до отпускания лока модели
родителя**. Обработчик и проснувшиеся wait родителя должны получить этот
лок, поэтому не могут исполняться до регистрации треда и публикации
результата. Нативный лок записи завершения не удерживается при выполнении
пользовательского кода. Executor ребёнка не ждёт обработчик.

В примере выше обработчик печатает true, 7, 7 ровно один раз. Это обычный
программный тред родительской VM с доступом к своим замыканиям; exit в
обработчике относится к родителю. Wait не ждёт завершения обработчика.
Даже если последний обычный пользовательский тред завершится сразу после
wait, уже зарегистрированный обработчик удерживает живое исполнение до
собственного завершения. Подписка сама по себе не продлевает жизнь
родителя; наличие wait по наблюдаемому ребёнку не требуется. Возвращаемый
обработчиком результат игнорируется и не остаётся скрытым корнем join.

При stop родителя или естественном завершении последнего треда удаляются
непринятые регистрации соответствующих живых исполнений и их корни.
Регистрация, уже принятая допущенным тредом, удерживается до окончания
именно этого треда, в том числе при исключении, exit и stop. Проверка stop
в общем допуске является тем же моментом принятия, что у обычного spawn.
Если stop пришёл после допуска, применяются существующие правила жизни
тредов; остановленная VM не воскрешается. Запоздавший результат не
доставляется в новую эпоху REPL. При отказе ОС в запуске обработчика
временный тред и корень откатываются, повторного события нет, итог
ребёнка публикуется без задержки. Подробная диагностическая политика
исключений/отказов остаётся отдельной задаче #1038.

Детерминированный внешний стенд удерживает реальный обработчик на
файловом сигнале и наблюдает возврат wait до снятия блокировки. Отдельно
проверяется завершение последнего обычного треда при уже зарегистрированном
обработчике. Другой сценарий убирает единственную пользовательскую ссылку
до завершения наблюдаемого ребёнка, сохраняет живого родителя ожиданием
независимого соседа и проверяет идентичность пришедшего объекта без wait
по наблюдаемому ребёнку. Реальные последовательные исполнения той же VM
доказывают отсутствие вызова старого обработчика во время новой эпохи.
Нативный стенд проверяет единственный токен стадии FINISHING, общий
механизм spawn, запуск/отказ, освобождение GC-корней при обычном возврате,
исключении, exit и stop. Сценарий required native реально строит
модульный архив и запускает исходник старого ABI, вызывая нативную
специализацию в ребёнке и родительском треде обработчика.
