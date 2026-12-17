# Local VM exit research / Исследование локального выхода VM (#1011)

Baseline: master 535c64169c8f4c82b58595dfaf40b55c4f5ba5c2. This changes no runtime or native linking behavior.

| Owner | Stop boundary | Lifetime and publication |
| --- | --- | --- |
| VM execution/frame owner | VM instruction and explicit scheduler yield | Revoke permission to run more user code; drain or cancel local waiters before destroying stacks and roots. |
| Generated C activation | Safe points whose result propagates through every native caller | A service can select an exit result and unwind cooperatively, but cannot repeat committed output or fall back into the VM. Native return is not equivalent to completion. |
| Foreign module activation | Call returns, or the API provides an explicit cancellation handshake | Uncooperative spin has no usable safe point. A blocking call without cancellation must retain its context, library, and reachable data; releasing the GIL does not transfer their lifetime. |
| Interpreter/process registry | After ownership/teardown barrier | Publish the per-VM exit code once (the first accepted request selects it); dispatch onExit before waiters are released. Preserve the initial VM result separately from descendants. |

| Владелец | Точка остановки | Срок жизни и публикация |
| --- | --- | --- |
| VM и её кадры | Граница инструкции или явная передача управления | Запретить новый пользовательский код; отменить или дождаться локальных операций до освобождения стеков и корней. |
| Активация сгенерированного C | Проверка остановки, результат которой передают все нативные вызывающие функции | Сервис выбирает код, а код C выходит кооперативно. Уже совершённые эффекты не повторяются, отката в VM нет. |
| Внешняя библиотека | Возврат из вызова либо подтверждение поддерживаемой отмены | Бесконечный цикл не имеет безопасной точки. Блокирующий вызов без отмены удерживает контекст, библиотеку и доступные данные. Освобождение мьютекса не продлевает срок жизни само по себе. |
| Реестр интерпретатора | После барьера владения и очистки | Опубликовать exitCode один раз, уведомление выполнить перед разблокировкой wait; отдельно сохранить код исходной VM. |

Baseline separates ordinary completion from explicit exit: ordinary completion joins workers before destroy_process; submit_exit_request checks arity/type/range and initializer status then calls process_exit_request, a global nonreturning terminator. Native request_exit currently feeds that same gate; public child.stop is not implemented. Existing integration.native_exit.loop-* and block-* prove the global terminator with a readiness handshake, not local exit. Their noncooperative adapters are function pointers in the test host, not dynamic libraries; legacy-call-* is separately dynamically bound but does not demonstrate a blocked sibling. See #207 and docs/module-exit-api.md.

For an uncooperative call, allow the stop request to return, keep the target quarantined with its activation and resources, and let unrelated VMs continue. Do not mark the target finished until all leases drain. If a truly untrusted workstation extension must be forcibly reclaimable, that requires separate OS process isolation rather than tearing down a shared process thread. This is outside the first implementation. #207's bounded process-wide exit behavior should remain for the last-VM / host boundary where it is valid; never invoke it to implement a local stop while an unrelated VM is alive.

## Reproduction / Как воспроизвести

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target native_exit_scenarios
ctest --test-dir build -R '^integration.native_exit\.' --output-on-failure
```

The eight `research-*` cases compile a real platform SO/DLL. They cross spin/OS condition wait, VM exit/native `request_exit`, and last VM/live sibling. The ready check synchronizes with the target worker; on POSIX it acquires the lock released by the condition wait. On Windows the worker confirms its private nonsignaled event before entering its indefinite wait, without claiming to observe the scheduler parking the thread. The optional sibling is a second VM running in its own OS thread; its distinct native activation acknowledges entry before the target proceeds. The observed legacy behavior is status 7, no continuation marker and no return to the embedding host, even with a running sibling. The subprocess deadline is only a hang detector. Linux Release: all 36 native-exit cases including these eight passed. The same cases are registered for Windows CI; this reports baseline behavior, not an implementation of local stop.

Восемь тестов `research-*` компилируют настоящую SO/DLL. Во всех сочетаниях проверяются бесконечный цикл или ожидание условия ОС, выход из VM или нативный `request_exit`, последняя VM или работающая соседняя VM. Подтверждение входа синхронизировано с целевым тредом; на POSIX проверка захватывает мьютекс, освобождённый при ожидании условия. В Windows тред подтверждает создание своего несигнального события перед бесконечным ожиданием; момент остановки треда планировщиком не проверяется. Соседняя VM выполняется в отдельном треде ОС и отмечает вход в собственный нативный вызов до дальнейшего запуска цели. Текущий результат: код 7, нет маркера продолжения или возврата в хост, даже если соседняя VM работает. Тайм-аут только выявляет зависание. Linux Release: прошли все 36 тестов, включая восемь новых. Эти же тесты зарегистрированы в Windows CI. Они фиксируют поведение до реализации локальной остановки.
