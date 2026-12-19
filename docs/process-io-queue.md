# Native I/O queue

A private queue starts at most one operation and hands queued requests to
its driver in FIFO order. A ticket owns a copy of its input or a zeroed read
buffer. The caller and queue each retain it; starting an operation transfers
the queue reference to the driver. The controller keeps the queue alive
until all callers and the driver release their tickets.

Completion and cancellation use a short queue mutex, never a resource or
OS I/O lock. Completion preserves a result that won first. Cancellation
wakes the active and queued callers, leaves their result slots untouched
and prevents queued operations from starting. A stalled driver retains only
native state; a late result cannot be delivered or re-executed. A wait
rechecks its own ticket after every notification. This layer has no
production worker and changes neither streams, VM, OS calls nor close.

# Нативная очередь ввода-вывода

Внутренняя очередь запускает не больше одной операции и отдаёт запросы
драйверу по FIFO. Дескриптор владеет копией входных данных или обнулённым
буфером чтения. Вызывающий и очередь удерживают по ссылке; при запуске
ссылка очереди переходит драйверу. Контроллер удерживает очередь, пока
вызывающие и драйвер не освободят свои дескрипторы.

Результат и отмена выбираются под коротким мьютексом очереди, без мьютекса
ресурса или операции ОС. Уже опубликованный результат сохраняется. Отмена
будит активного и ожидающих, не записывает их выходные значения и не даёт
запустить очередь. У занятого драйвера остаются только нативные данные;
его поздний результат не доставляется и операция не повторяется. После
каждого пробуждения проверяется свой дескриптор. Производственный тред,
стримы, VM, вызовы ОС и close здесь не меняются.
