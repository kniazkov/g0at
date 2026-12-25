# Same-named Windows DLLs / Одноимённые DLL на Windows

- Contract / Контракт: [#1010 §§9, 105.1, 106.1, 106.3](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947036106),
  [#1139](https://github.com/kniazkov/g0at/issues/1139).
- Guide and result table / Руководство и таблица результатов:
  [English](../../../../docs/windows-dll-isolation.md),
  [Русский](../../../../docs/windows-dll-isolation.ru.md).
- Runnable pre-VM sketch / Исполняемый стенд до VM:
  [fixture](../../../../test/windows_isolation/fixture.c),
  [driver](../../../../test/windows_isolation/experiment.c),
  [manifest generation](../../../../test/windows_isolation/prepare.cmake),
  [CTest](../../../../test/windows_isolation/CMakeLists.txt).
- Observed isolated results / Получено с изоляцией:
  A, B, A → `1111, 2221, 1112`; B, A, B → `2221, 1111, 2222`.
- Verified Windows profiles and logs are listed in the guides /
  Проверенные профили Windows и ссылки на логи указаны в руководствах.
- The real `loader` mode still needs VM integration; no window opens here /
  Для режима `loader` ещё нужна интеграция с VM; стенд не открывает окно.

- #1271 static graph qualification / Статическая проверка:
  [EN](../../../../docs/windows-pe-qualification.md),
  [RU](../../../../docs/windows-pe-qualification.ru.md).
  `core.extension_pe_graph` checks portable PE32/PE32+ and real verified GBIN
  leases; `core.extension_pe_real` qualifies real journal/badge/ink DLLs
  without loading them. / Проверены граф, IAT, хеши и отрицательные случаи;
  активация и действительная привязка относятся к #1273.

- #1273 internal SxS receiver / Внутренний приёмник SxS:
  [EN](../../../../docs/windows-sxs-receiver.md),
  [RU](../../../../docs/windows-sxs-receiver.ru.md).
  `core.extension_sxs` uses real SDK DLLs on Windows. Local cross compilation
  does not establish runtime acceptance. / Реальный прогон Windows обязателен;
  публичная интеграция VM остаётся отдельной задачей.

- #1277 [qualified mapped exports](../../../../docs/native-extension-exports.md) / [проверенные экспорты](../../../../docs/native-extension-exports.ru.md): own symbol checks, no invocation; Linux actual and Windows hosted tests.

- #1278 [descriptor contract](../../../../docs/native-extension-contract.md) / [контракт дескриптора](../../../../docs/native-extension-contract.ru.md): checked group readiness and permanent refusal; VM native/callable remains separate.

- #1279 [state lifecycle](../../../../docs/native-extension-state.md) / [жизненный цикл состояния](../../../../docs/native-extension-state.ru.md): internal SDK fixtures, no public frame; #1280, #1147 and #1149 remain independent integration steps.
