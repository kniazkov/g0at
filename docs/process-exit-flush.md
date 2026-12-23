# Bounded native output flush

## English

`lib/process/exit_flush.h` provides a one-shot native batch for settling at most two independent output receivers. The internal VM-local exit mode uses it; the Goat `exit()` builtin and the existing process-wide shutdown watchdog are unchanged until the public transition in #1021.

Arm the lanes before selecting an exit result. Arming may need to create OS threads and must not run on the accepted exit path. A lane that could not be armed is unavailable; the caller must not substitute a synchronous flush. Dispatch once with the monotonic timestamp of exit selection. Both lanes and the observer share the same absolute cutoff, one second after that timestamp. Queue time, backend lock or lease acquisition, and the actual I/O all count against the same deadline.

Dispatch transfers only the receivers identified by its return bitmask. Other slots still belong to the caller. Each transferred receiver owns only native state, and its lane disposes of it once. Call `admit_exit_flush_io()` after any backend wait and immediately before a physical write or flush, including a second physical call within the same operation. The gate is valid only during that callback. The batch lock protects state and notifications only; no receiver code or disposal runs under it.

An outcome settles early only after its result reaches the observer state before the cutoff. At the cutoff, unresolved slots time out rather than report success. The cutoff cannot cancel a physical call already admitted: that call may return later but cannot publish a result or use VM state. The caller can relinquish the batch without waiting for that cleanup. Production uses a monotonic timed condition; controlled test clocks explicitly notify the batch when advanced.

### VM binding

Only an explicitly opted-in VM prepares its two lanes and default native output handles before execution. Ordinary VMs allocate no lanes. On the winning local-exit selection, the adapter records monotonic time and snapshots the actual stdout and stderr native controls under the model lock. A shared resource control is submitted once even if two stream objects refer to it. A worker only owns the native control and its immutable flush function; it takes the resource lease and rechecks the deadline immediately before calling the backend. A lane that could not be prepared has no synchronous fallback.

The active VM run settles this stage without the model lock, before returning its terminal code. The other VM can continue, and each run keeps its own deadline. Error, closed output, unavailable lane or timeout cannot replace the selected code (including zero). A late call may make bytes physically visible but cannot replay a write, publish a result or access the VM. Normal native-resource close/disposal still applies independently of this final flush stage.

## Русский

`lib/process/exit_flush.h` содержит одноразовую нативную операцию для ожидания сброса не более двух независимых выходов. Она подключена только к внутреннему режиму локального завершения VM. Встроенный `exit()` Goat и существующий watchdog завершения процесса не меняются до переключения в #1021.

Подготовьте исполнителей до выбора результата exit. Подготовка может потребовать создания Тредов ОС и не должна выполняться после принятия exit. Если исполнитель не запустился, соответствующий выход недоступен: синхронного запасного пути нет. Запуск передаёт монотонную метку выбора результата exit. У обоих исполнителей и ожидающего один абсолютный дедлайн: через секунду после этой метки. В эту секунду входят очередь, получение блокировки или доступа к ресурсу и собственно I/O.

Передаётся владение лишь теми получателями, биты которых выставлены в результате запуска. Остальные остаются у вызывающего. Переданные получатели владеют только нативным состоянием; исполнитель освобождает его ровно один раз. После ожидания backend и непосредственно перед физической записью или сбросом, включая второй вызов в той же операции, нужно проверить допуск через `admit_exit_flush_io()`. Объект проверки действителен только внутри вызова backend. Под блокировкой пачки изменяются только состояние и уведомления; код получателей и освобождение под ней не выполняются.

Результат считается полученным досрочно, только если опубликован до отсечки. При наступлении дедлайна незавершённая операция получает результат «истёк срок», а не «успех». Дедлайн не прерывает уже допущенный системный вызов: тот может вернуться позднее, но уже ничего не публикует и не обращается к VM. Вызывающий освобождает свою долю владения без ожидания нативной очистки. В обычном режиме используется условная переменная с монотонным дедлайном, в тесте управляемые часы явно уведомляют операцию о продвижении времени.

### Подключение к VM

Только VM с явно включённым локальным завершением подготавливает два исполнителя и стандартные нативные выходы до начала выполнения. Обычные VM не создают эти Треды. При принятии первого исхода фиксируется монотонная метка и под блокировкой модели снимается снимок фактических stdout и stderr. Один нативный объект владения сбрасывается один раз, даже если на него ссылаются два разных Стрима. Исполнитель удерживает только нативный ресурс и его неизменяемую функцию сброса; он получает доступ к ресурсу и проверяет дедлайн непосредственно перед вызовом backend. Если исполнителя подготовить не удалось, синхронного сброса вместо него нет.

Активный запуск VM ожидает стадию сброса без блокировки модели, прежде чем вернуть код завершения. Соседняя VM продолжает работу, у каждого запуска свой дедлайн. Ошибка, закрытый выход, недоступность исполнителя или истечение срока не заменяют принятый код, включая ноль. Уже начатый вызов может физически вывести данные позднее, но не повторяет запись, не публикует результат и не обращается к VM. Обычное закрытие и освобождение нативных ресурсов остаётся отдельной стадией.
