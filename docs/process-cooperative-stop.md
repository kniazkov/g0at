# Cooperative stop at bytecode boundaries

The host can request a stop while it retains the VM. A single atomic slot
selects the first code, including zero, without waiting for the execution
mutex. The dispatcher then stops at an instruction boundary, without running
user catch/finally handlers. The host notifies join waiters under their
execution mutex: a waiter either observes the published stop or is notified.
A spawn admitted before a concurrent stop is counted before its worker can
run; subsequent spawns are declined. Ordinary return still waits until the
VM's own workers finish.

The request is cooperative and can wait for the execution mutex to deliver
its notification. It does not cancel native calls, OS I/O, cross-VM waits,
or dynamic initializers. This step does not change public `exit`.

# Кооперативная остановка на границах инструкций

Хост может запросить остановку, пока удерживает VM. Первый код, включая
ноль, атомарно принимается без ожидания мьютекса исполнения. Диспетчер
останавливается на границе инструкции, не вызывая пользовательские
catch/finally. Для пробуждения `join` хост берёт тот же мьютекс, что и
ожидающие: они либо увидят уже принятый запрос, либо получат уведомление.
Допущенный до остановки `spawn` учитывается до старта треда. Последующие
запуски отклоняются. Обычный возврат по-прежнему ждёт свои треды.

Остановка кооперативная: отправка уведомления может ждать мьютекс исполнения.
Отмена нативных вызовов, ввода-вывода, межпроцессных ожиданий и динамических
инициализаторов здесь не добавляется. Публичный `exit` не меняется.
