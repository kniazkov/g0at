# Cancelling a VM's private I/O wait

A reviewed caller publishes its GC participation before releasing the VM
lock. Its stop hook owns no managed state and cancels only that ticket.
The waiting caller retains the ticket until the hook is removed; the
driver retains its own reference through a late result. The order is
VM then queue on notification, never queue then VM. A source disconnect
cancels the source queue without setting the stop status of any VM.
No native worker, real stream adapter, OS call or public API changes here.

# Отмена внутреннего ожидания I/O у VM

На проверенной границе ожидания регистрация GC публикуется до снятия
блокировки VM. Уведомление остановки касается только одного дескриптора.
Вызывающий удерживает дескриптор до снятия уведомления, а драйвер сохраняет
свою ссылку до позднего ответа. Уведомление берёт сначала мьютекс VM,
затем очереди; ожидающий освобождает мьютекс очереди до возврата в VM.
Отключение источника отменяет его очередь, но не останавливает ни одну VM.
Реальные стримы, операции ОС, нативный ABI и публичный API не меняются.
