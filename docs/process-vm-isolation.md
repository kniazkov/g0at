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
