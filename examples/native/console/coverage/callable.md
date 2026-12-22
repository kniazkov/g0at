# Callable values / Вызываемые значения

- Contract / Контракт: [#1010 §§4, 7](https://github.com/kniazkov/g0at/issues/1010),
  [#1123](https://github.com/kniazkov/g0at/issues/1123).
- Guide / Руководство: [English](../../../../docs/operator-call.md#probing-callability),
  [Русский](../../../../docs/operator-call.ru.md#probing-callability).
- Run / Запуск: `goat --native off --optimize none test/data/native-operators/callable.goat`
  or / или `goat --native auto test/data/native-operators/callable.goat` from the
  repository root / из корня репозитория.
- Expected output / Ожидаемый вывод:
  [callable.txt](../../../../test/data/native-operators/callable.txt).
  CTest `native.operators.callable` also checks the saved bytecode / также
  проверяет сохранённый байткод.
- Not implemented in this step / Не реализовано в этом шаге: extension
  availability and load-failure state / доступность расширений и состояние
  после ошибки загрузки ([#1138](https://github.com/kniazkov/g0at/issues/1138)).
  This fixture does not open a window / этот тест не открывает окно.
