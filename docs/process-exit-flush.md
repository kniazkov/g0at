# Bounded native output flush

## English

`lib/process/exit_flush.h` provides a one-shot native batch for settling at most two independent output receivers. It is not wired into a VM or to the Goat `exit()` builtin. The existing process-wide shutdown watchdog is unchanged.

Arm the lanes before selecting an exit result. Arming may need to create OS threads and must not run on the accepted exit path. A lane that could not be armed is unavailable; the caller must not substitute a synchronous flush. Dispatch once with the monotonic timestamp of exit selection. Both lanes and the observer share the same absolute cutoff, one second after that timestamp. Queue time, backend lock or lease acquisition, and the actual I/O all count against the same deadline.

Dispatch transfers only the receivers identified by its return bitmask. Other slots still belong to the caller. Each transferred receiver owns only native state, and its lane disposes of it once. Call `admit_exit_flush_io()` after any backend wait and immediately before a physical write or flush, including a second physical call within the same operation. The gate is valid only during that callback. The batch lock protects state and notifications only; no receiver code or disposal runs under it.

An outcome settles early only after its result reaches the observer state before the cutoff. At the cutoff, unresolved slots time out rather than report success. The cutoff cannot cancel a physical call already admitted: that call may return later but cannot publish a result or use VM state. The caller can relinquish the batch without waiting for that cleanup. Production uses a monotonic timed condition; controlled test clocks explicitly notify the batch when advanced.

## Русский

`lib/process/exit_flush.h` содержит одноразовую нативную операцию для ожидания сброса не более двух независимых выходов. Она пока не подключена к VM или встроенному `exit()` Goat. Существующий watchdog завершения процесса не меняется.

Подготовьте исполнителей до выбора результата exit. Подготовка может потребовать создания Тредов ОС и не должна выполняться после принятия exit. Если исполнитель не запустился, соответствующий выход недоступен: синхронного запасного пути нет. Запуск передаёт монотонную метку выбора результата exit. У обоих исполнителей и ожидающего один абсолютный дедлайн: через секунду после этой метки. В эту секунду входят очередь, получение блокировки или доступа к ресурсу и собственно I/O.

Передаётся владение лишь теми получателями, биты которых выставлены в результате запуска. Остальные остаются у вызывающего. Переданные получатели владеют только нативным состоянием; исполнитель освобождает его ровно один раз. После ожидания backend и непосредственно перед физической записью или сбросом, включая второй вызов в той же операции, нужно проверить допуск через `admit_exit_flush_io()`. Объект проверки действителен только внутри вызова backend. Под блокировкой пачки изменяются только состояние и уведомления; код получателей и освобождение под ней не выполняются.

Результат считается полученным досрочно, только если опубликован до отсечки. При наступлении дедлайна незавершённая операция получает результат «истёк срок», а не «успех». Дедлайн не прерывает уже допущенный системный вызов: тот может вернуться позднее, но уже ничего не публикует и не обращается к VM. Вызывающий освобождает свою долю владения без ожидания нативной очистки. В обычном режиме используется условная переменная с монотонным дедлайном, в тесте управляемые часы явно уведомляют операцию о продвижении времени.
