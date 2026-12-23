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
