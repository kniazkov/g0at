# Extension descriptor / Описание расширения

| Specification | Example and expected result | Check |
| --- | --- | --- |
| [§§1, 8–9, 65–66](https://github.com/kniazkov/g0at/issues/1010), [#1131](https://github.com/kniazkov/g0at/issues/1131) | `journal/journal.gmod.in`: independent `extensions`, module-local function key, platform files; both variants inventoried without loading. / Независимая таблица, индекс обоих вариантов без загрузки. | `core.json`, `integration.module_sources` |
| [§107.2](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947251497) | `journal/CMakeLists.txt`: one setting feeds the C descriptor and generated `.gmod`; variant revisions 1/2 preserved. / Единый источник ревизии SDK и описания. | `core.json`, `integration.module_sources` |
| [§66](https://github.com/kniazkov/g0at/issues/1010) | Existing files preflight; missing path fails; packing is explicitly refused until #1133. / Готовые файлы проверяются, неполная публикация запрещена. | `integration.module_sources`, `integration.module_cli.basic`, `format.schema.*` |

Guides: [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md).
`journal.goat` and `native/entry.c` are prototypes. No Goat call or window is
implemented by #1131. / Привязка и точка входа — заглушки; окна и вызова пока нет.
