# Cancelling an internal completion wait

A waiting VM owns a private native wait ticket which holds the target
completion record alive. Its scoped stop hook only cancels that ticket.
Cancellation and publication race under the target record mutex. If
publication wins, the waiter can read the result; if cancellation wins,
the result slot is not written. The target is unaffected and late
observers can still read its result, including zero.

Hooks are registered and removed under the waiting VM lock. Stop acquires
that lock before the record mutex. The wait releases the record mutex
before taking the VM lock back. A GC-enabled caller must publish its
participation at a reviewed wait boundary. The hook is unlinked before
its ticket is released. This internal hook leaves a place to integrate I/O
later; it introduces neither OS I/O cancellation nor a public API.

# Отмена внутреннего ожидания процесса

Ожидающая VM владеет отдельным нативным дескриптором, удерживающим запись
другой VM. Остановка отменяет только ожидание. Публикация и отмена
соревнуются под мьютексом записи: если результат уже опубликован, его
можно прочитать; если первой пришла отмена, выходное значение не
записывается. Целевая VM продолжает работу, а поздним наблюдателям
доступен её результат, включая ноль.

Обработчик регистрируется и снимается под мьютексом ожидающей VM.
Уведомление захватывает сначала мьютекс VM, затем мьютекс записи;
ожидание освобождает мьютекс записи до восстановления блокировки VM.
При включённом GC вызывающий публикует свою регистрацию на проверенной
границе ожидания. Обработчик снимается до освобождения дескриптора.
Это внутреннее место для последующего подключения ввода-вывода, без
отмены операций ОС и без публичного API.
