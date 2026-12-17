# Internal Goat process completion

The completion record is native and reference-counted independently from the VM
and its public child object. Finisher and waiter tickets keep it alive as
needed; it never owns Goat-heap objects. A caller must already hold a reference
to use or retain the record. A ticket must not be copied or used concurrently.

| State | Meaning |
| --- | --- |
| Created | A launch may be reserved. A failed launch releases the reservation without changing state. |
| Running | Launch was committed before the new executor was released. Another launch cannot succeed. |
| Finishing | The first return, uncaught exception, explicit exit, or stop request selected the outcome. Code zero is a valid outcome. Only its finisher owns the cleanup/publication right; no result is visible yet. |
| Finished | Cleanup finished and the permanent result is visible to current and future readers. |

Waiters keep their own native ticket and check the finished predicate under the
same mutex as publication. This handles both a quick finish before the first
wait and spurious wakeups. A pending opaque observer ID becomes a delivery
under that mutex before waiters are notified. A consumer may take the ID once;
registration and delivery here do not execute user callbacks. VM registration,
cancellation, scheduling callbacks and the public `Process.create()` API are
later steps. The behavior of existing Goat VM entrypoints and `exit` is unchanged.

# Внутренняя запись завершения процесса Goat

Нативная запись имеет собственный счётчик ссылок и живёт независимо от VM
и публичного объекта ребёнка. Дескрипторы завершения и ожидания удерживают
запись; сама запись не владеет объектами кучи Goat. Для обращения к записи
у вызывающего уже должна быть ссылка. Дескриптор нельзя копировать или
использовать одновременно из нескольких тредов.

| Состояние | Значение |
| --- | --- |
| Создан | Запуск можно зарезервировать. Неудачный запуск освобождает резервирование и не меняет состояние. |
| Выполняется | Запуск подтверждён перед разрешением исполнения на новом треде. Повторный запуск невозможен. |
| Завершается | Первый возврат, необработанное исключение, явный выход или остановка определили исход. Код 0 допустим. Только победитель вправе выполнить очистку и опубликовать результат; пока результат не виден. |
| Завершён | Очистка завершена, итог доступен всем текущим и будущим читателям. |

Каждый ожидающий удерживает нативный дескриптор и проверяет состояние под
тем же мьютексом, что используется при публикации. Поэтому быстрый выход
и ложные пробуждения не теряются. Зарегистрированный числовой ID наблюдателя
переходит в слот выдачи под этим мьютексом до пробуждения ожидающих.
Забрать ID можно один раз; пользовательские обработчики запись не вызывает.
Реестр VM, остановка, запуск обработчиков и публичный API `Process.create()`
добавляются отдельными шагами. Действующие точки входа VM и поведение `exit`
не меняются.
