# Stop during module initialization and GC coordination

Module initializer contenders now wait under the VM execution mutex on a
condition shared with stop notification. They leave their initializer wait
and GC observation together. The initializer owner still unwinds its frame
and releases the gate; an interrupted initializer does not publish a ready
module. The dispatcher returns the saved stop code. GC does not admit a new
cycle once stop is observed, but admitted cleanup completes normally.
This does not interrupt native execution or OS I/O.

# Остановка при инициализации модулей и координации GC

Ожидающие инициализации проверяют условие под мьютексом исполнения VM.
При остановке они снимают и регистрацию ожидания, и регистрацию GC.
Владелец инициализатора завершает очистку своего кадра и освобождает
блокировку, не публикуя модуль как готовый. Диспетчер возвращает сохранённый
код остановки. После наблюдения остановки GC не начинает новый проход,
но уже начатая очистка завершается штатно. Нативное исполнение и ввод-вывод
ОС здесь не прерываются.
