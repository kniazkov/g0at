# Internal Goat process registry

The interpreter supervisor owns a native registry. Each admitted VM has a
separate native registration; the registry does not own its heap or keep the
parent alive. The ordinary CLI return path waits for the registry to empty and
uses the initial registration's saved result, even if it is zero. Only the
initial VM contributes the CLI result. Individual VMs tear down independently.

A launcher adds a reservation under the same lock used to retire members. A
prepared child with no reservation does not count. A successful OS launch
commits the reservation before its executor is allowed to create or use the VM.
A failed launch rolls back only the reservation. A parent which retired first
cannot add a child; a reservation which won first keeps the registry open until
it is committed and retired or rolled back. Registrations are native, must
live through their final operation, and must not be copied.

The integration fixture runs real independent VMs on OS threads and controls
retirement with signals. It checks initial-before-child and child-before-initial,
siblings, three generations, immediate finish and rejected OS launch. The
public `Process.create().start()` (#1033) uses the same reservation before
starting a detached native executor. Heap-owned registrations are released
under the registry lock, before host quiescence. A dispatched bounded-exit
cleanup may still own native resources; the registry records that exception
to the host-wide allocation check. Ordinary retirement never sets it.

# Внутренний реестр процессов Goat

Нативным реестром владеет управляющий код интерпретатора. У каждой допущенной
VM своя нативная регистрация. Она не владеет кучей VM и не удерживает родителя.
На штатном выходе CLI ждёт опустошения реестра и возвращает сохранённый код
исходной VM, в том числе 0. Коды потомков его не меняют. Каждая VM освобождается
независимо от потомков.

Запуск резервируется под той же блокировкой, что используется для выбытия.
Подготовленный, но не зарезервированный ребёнок не учитывается. При успешном
запуске регистрация подтверждается до допуска треда к созданию или
исполнению VM. При отказе откатывается только резервирование. Если родитель
выбыл первым, новый запуск отклоняется. Если резервирование было первым,
реестр ждёт его подтверждения и завершения или отката. Нативная регистрация
должна жить до конца последней операции; копировать её нельзя.

Интеграционный тест запускает независимые VM на тредах ОС и задаёт порядок
сигналами. Проверяются оба порядка завершения исходной и дочерней VM, два
независимых ребёнка, три поколения, мгновенное завершение и отказ ОС. В
публичном `Process.create().start()` (#1033) используется тот же механизм
резервирования до запуска отсоединённого треда ОС. Регистрация из native heap
освобождается под lock реестра до наблюдения его опустошения. Отложенный
после bounded exit flush может ещё владеть нативными ресурсами; реестр
учитывает это исключение из общей проверки памяти. Штатное выбытие его не
устанавливает.
