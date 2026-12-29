# Console coverage: extension declaration / Объявление расширения

| Contract / Контракт | SDK and example / SDK и пример | Executable check / Проверка |
| --- | --- | --- |
| [#1130](https://github.com/kniazkov/g0at/issues/1130), [#1010](https://github.com/kniazkov/g0at/issues/1010) §§1, 65, 105.4 | [EN](../../../../docs/extension-abi-v1.md), [RU](../../../../docs/extension-abi-v1.ru.md): one descriptor, optional block and handlers | [extension.abi.v1](../../../../test/extension_abi/CMakeLists.txt): empty, init-only and aligned-state independent images |
| [#1010 §107](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947251497) | [Frozen revision 1 header](../../../../test/extension_abi/frozen_extension_v1.h) | Same image with short, original and extended service table in the test host; final real VM coverage is #1150. |

The real mandatory host call prefix is checked separately by
`core.extension_call` ([#1306](https://github.com/kniazkov/g0at/issues/1306));
its public loader and actual extension entry are still pending. /
Действительные обязательные сервисы проверяются отдельно, публичная загрузка
и исполнение ещё не готовы.

This checks the C declaration that the future `journal/native/entry.c` uses.
The `loader` mode of the console example and the VM state lifecycle are not
implemented by this step. / Проверяется Си-объявление для будущего
`journal/native/entry.c`. Режим `loader` и жизненный цикл VM пока не реализованы.
