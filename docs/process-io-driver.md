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
