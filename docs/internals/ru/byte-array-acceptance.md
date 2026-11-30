# Приёмка ByteArray (#571)

Полный контракт: #558. Галочка приёмки ставится только после успешного CI Linux/Windows и слияния PR.

| Контракт | Проверки |
| --- | --- |
| Компактность, capacity, overflow, clear/shrink, уничтожение | core.byte_buffer, core.byte_array |
| Прототип, init, наследование, clone/flat, immutable, length | core.byte_array, byte_array_model |
| Строгие типы и диапазоны, отсутствие частичной мутации | core.byte_array, byte_array_mutation, byte_array_ranges |
| append/<<, resize/fill, self append, overlap, slice, indexOf | core.byte_buffer, byte_array_mutation, byte_array_ranges |
| Грамматика, границы, регистр, ошибки, roundtrip всех 256 байтов | core.byte_literal, byte_array_literals, byte_array_values |
| Свежесть, неизменяемый образ, жизнь после освобождения образа | core.byte_image, byte_array_literals, byte_array_native |
| Равенство, чужие типы, overrides, truth, identity keys, snapshot | core.byte_array, byte_array_values |
| UTF-8, NUL/BOM/non-BMP, ошибки, независимость | core.byte_literal, byte_array_utf8 |
| Решётка, эффекты, aliases, unknown calls | core.byte_lattice, byte_array_analysis, byte_array_admission |
| Импорт/экспорт, приватность, отказ init, inspect/merge/hash | integration.byte_array_modules |
| Native ownership, исключения без replay | byte_array_native |
| Повреждённые образы, сроки жизни, баланс памяти | core.byte_image |
| Циклические пользовательские поля, корни, GC | core.byte_array |

Все byte_array_* сценарии входят в native.byte_array: source/GBIN, optimize none/all,
native off/auto/required в поддержанных сочетаниях. Сравнивается точный вывод,
required требует успешных native-входов, сохранённый код запускается без компилятора.
Модули проверяют представительные данные, а не каждую комбинацию каждого метода.
Native остаётся гибридным: [контракт](byte-array-native.md).

Добавлено 20 000 операций с фиксированным seed над двумя буферами в сравнении
с независимыми фиксированными C-массивами. Источник заранее копируется для overlap
и self append. После каждого шага сравниваются оба буфера, включая ошибочные диапазоны.
После уничтожения память возвращается к исходному уровню.

В 147-байтовом эталонном образе перебираются все 1176 одиночных инверсий битов,
все усечённые префиксы и отдельные неверные поля. Допустимые мутации освобождаются
без исполнения: не всякая мутация обязана быть ошибочной. Каждый случай проверяет
баланс памяти. Случайных seed и неограниченного fuzz в CI нет.

Рост payload до 65 536 байтов не увеличивает число управляемых объектов.
Прирост памяти равен capacity с накладными расходами менее 1 КиБ; clear/shrink
возвращает исходное потребление. Clone/slice и циклические поля проверяются отдельно.

После сборки: `ctest --test-dir build -L byte-array --output-on-failure`.
Для ASan/UBSan отдельная Debug-сборка с
`-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"`, затем
`ctest --test-dir build-asan -R '^core.byte_'`. Windows подтверждается Windows CI.

API, returns, ошибки, наследование: [архитектура](byte-array-architecture.md).
[Значения](https://github.com/kniazkov/g0at/blob/master/docs/byte-array-values.ru.md), [UTF-8](https://github.com/kniazkov/g0at/blob/master/docs/string-utf8.ru.md),
[совместимость модулей](byte-array-modules.md). Исполняемые примеры — functional
byte_array_* fixtures. Локальный Linux-прогон не заменяет итоговый CI.
