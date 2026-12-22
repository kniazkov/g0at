# Native I/O worker ownership

A native supervisor gives the worker one admitted queue ticket and a
retained resource control. The worker invokes only a native callback and
holds its resource lease through the operation. The caller can cancel
and release its ticket without waiting for the lease, close or thread
join. Finishing discards a late result and releases the worker's
references exactly once. Automatic last-owner cleanup belongs to the
worker; explicit close still uses the existing resource-control contract.

The native supervisor retains the queue and joins the worker outside VM
and resource locks. No Goat thread, stack, stream view or heap object is
passed to the worker. This step provides the driver and verifies a real
local channel; it does not wire the public streams or alter the ABI.

# Владение нативным рабочим тредом I/O

Нативный супервизор передаёт рабочему треду одну допущенную заявку и
удерживаемый ресурс. Рабочий тред вызывает только нативную функцию и
сохраняет блокировку ресурса до конца операции. Клиент может отменить и
освободить заявку, не дожидаясь освобождения ресурса, close или join.
Поздний результат отбрасывается, ссылки треда снимаются ровно один раз.
Автоматическая очистка последнего владельца выполняется рабочим тредом;
явное close по-прежнему использует существующий контракт.

Нативный супервизор удерживает очередь и ждёт рабочий тред вне блокировок
VM и ресурса. Стек, тред Goat, вид стрима и объекты кучи ему не передаются.
Этот шаг проверяет драйвер на реальном локальном канале; публичные стримы
и ABI не меняются.

## Detached supervisor / Самостоятельный супервизор

The detached driver retains a supervisor reference to the queue and a
resource owner. Cancellation does not join the OS thread. The worker releases
its native ticket, drains its own automatic close, and drops the queue
reference before sending its optional native settlement notification.
Callers must cancel unmapped queued work before dropping their last owner.
An explicit close follows the ordinary resource-control contract. A launch
failure publishes the specified error and releases both retained owners.

Отделённый рабочий тред удерживает очередь и ресурс. Отмена не ждёт тред
ОС. После позднего ответа тред освобождает нативную заявку, выполняет свою
автоматическую очистку и снимает ссылку на очередь до отправки уведомления.
Отказ запуска публикует заданную ошибку и снимает обе удержанные ссылки.
Незапущенную очередь нужно отменить перед уходом её последнего владельца.
Явный close сохраняет прежний контракт; маршрутизация стримов не меняется.

### Per-resource FIFO / Очередь ресурса

The private supervisor owns one native FIFO and one resource owner. Producers
and an existing worker both attempt to claim the next ticket, but the queue
allows only one active ticket. Closing admission rejects future submissions and
cancels client results without waiting for the OS call. The native worker keeps
the resource until that call returns; unrelated supervisors are independent.
This primitive does not yet route VM streams or change their explicit close API.

Закрытый нативный супервизор отклоняет новые заявки и отменяет ожидаемые
результаты, не дожидаясь системного вызова. В каждый момент очередь выдаёт
только одну активную заявку. Тред удерживает ресурс до системного возврата;
супервизоры разных ресурсов работают независимо. Подключение стримов VM и
изменение их явного закрытия в этот слой не входят.

### VM byte operations / Байтовые операции VM

Before admitting a native byte request, the VM publishes an interruptible wait
boundary. A request takes its own write snapshot or read buffer and holds no model
object. After stop the model discards the result; the driver retains the request
until the syscall returns. One ticket covers the entire public operation, including
short writes and chunked read-all. Memory views, text views, positioning and native
printing do not use this byte route.

До приёма байтовой заявки VM проверяет и публикует прерываемую границу ожидания.
Снимок записи или буфер чтения принадлежит нативной заявке; объектов VM в ней
нет. При остановке поздний результат отбрасывается, но драйвер удерживает буфер
до системного возврата. Одна заявка охватывает всю операцию, включая короткие
записи и порции read-all. Память, текст, позиционирование и нативная печать не
используют этот байтовый путь.

Closing admission while a syscall is active leaves the resource with its worker.
If no ticket is active, release instead hands the resource back to ordinary model
cleanup immediately, even if an idle worker still has a supervisor reference.

Если системная операция ещё активна, ресурс остаётся у её треда. Если активной
заявки нет, ресурс сразу передаётся обычной очистке модели, даже если завершивший
работу тред ещё удерживает ссылку на супервизор.

After ordinary completion the VM lets an idle supervisor retire before exposing
the result. This barrier is only for native housekeeping: it is not taken when
a ticket is queued, an OS call is active, or stop discarded the result.

При обычном завершении перед выдачей результата VM даёт простаивающему
супервизору завершить служебную работу. Эта граница не ждёт поставленную
заявку или активный системный вызов и пропускается после остановки VM.

### VM text operations / Текстовые операции VM

A native encoding view owns a reference-counted LF and line-ending state. Its
queued requests keep that state and their output/decoder buffers alive without
retaining a model object. The view FIFO serializes text operations; the shared
resource lease orders aliases. Managed views continue to run synchronously.

The `input()` builtin retains its existing host behavior: stdout flush releases
its lease before stdin acquires one, with no pair of resource locks held.
Interruptible builtin input is separate from this text-view route. The print
builtin and native print ABI keep their existing output path.

Explicit close still reports flush and close errors in their original order.
During stop/teardown an implicit close marks the shared resource closing at
once, but if an alias holds its native lease the lease adopts the cleanup
rather than making VM teardown wait. Idle implicit close still uses the
ordinary model cleanup batch. The closing callback runs only after the lease
releases its lock.

Нативные заявки текстового вида удерживают собственные буферы и состояние
перевода строки, а не объекты VM. FIFO упорядочивает запросы одного вида;
общий lease сериализует операции разных видов над тем же ресурсом. Стримы
памяти работают как раньше.

Встроенный `input()` работает по-прежнему: flush stdout отдаёт lease до
получения lease stdin, две блокировки ресурсов одновременно не удерживаются.
Прерываемый ввод этой встроенной функции реализуется отдельно. Встроенная
печать и её нативный ABI не меняются.

Явное закрытие по-прежнему сообщает ошибки flush и close в прежнем порядке.
При остановке неявное закрытие сразу запрещает новые операции над общим
ресурсом. Если lease ещё удерживается, его тред забирает отложенную очистку;
VM не ждёт позднего возврата. Свободный ресурс закрывается через обычную
очередь очистки модели.

### Interruptible builtin input / Прерываемый встроенный ввод

The builtin submits stdout flush and stdin read as separate requests, in that
order. The output lease ends before stdin can be admitted. Closed stdout
remains optional, while a real flush error is returned. Both requests use
native-owned tickets and discard late results after process stop.

The outer direct no-GC module host may authorize its known recursive execution
frame for these two requests only. A no-GC include initializer instead presents
its own matching pause token and known lock depth after releasing the
initializer gate. Unknown recursive host calls and other waits do not use
either exception. No GC ownership rule is relaxed.

Встроенный `input()` ставит flush stdout и чтение stdin в очередь последовательно:
lease вывода освобождается до приёма чтения. Закрытый stdout не мешает вводу, но
реальная ошибка flush возвращается. Остановка отбрасывает поздний результат.

При прямом запуске модульного хоста без GC разрешён только известный внешний
рекурсивный кадр VM и только для этих двух заявок. При `include` инициализатор без GC подтверждает точный токен паузы и известную
глубину блокировки после освобождения своего gate. Ни то ни другое не
распространяется на произвольные рекурсивные вызовы хоста или другие ожидания.
