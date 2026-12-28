# Extension descriptor / Описание расширения

| Specification | Example and expected result | Check |
| --- | --- | --- |
| [§§1, 8–9, 65–66](https://github.com/kniazkov/g0at/issues/1010), [#1131](https://github.com/kniazkov/g0at/issues/1131) | `journal/journal.gmod.in`: independent `extensions`, module-local function key, platform files; both variants inventoried without loading. / Независимая таблица, индекс обоих вариантов без загрузки. | `core.json`, `integration.module_sources` |
| [§107.2](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947251497) | `journal/CMakeLists.txt`: one setting feeds the C descriptor and generated `.gmod`; variant revisions 1/2 preserved. / Единый источник ревизии SDK и описания. | `core.json`, `integration.module_sources` |
| [§66](https://github.com/kniazkov/g0at/issues/1010) | Existing files preflight; missing path fails; packing in #1245, ordinary Goat execution from #1137; extension calls not yet bound. / Готовые файлы проверяются, упаковка разрешена, обычный Goat-код исполняется с #1137, вызовы расширений ещё не привязаны. | `integration.module_sources`, `integration.module_cli.basic`, `format.schema.*` |

| [§§108.1,108.3](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947423509), [#1132](https://github.com/kniazkov/g0at/issues/1132) | `journal.gmod.in`: count has zero arguments, Integer result and readState effect; line/write have effects only; shorthand and explicit empty vs absent round-trip. Incomplete pair, invalid types/effects rejected. / Сохранены формы, различия, неполные и неизвестные отклонены. | `core.json`, `integration.module_sources`, `format.oracle.reference-artifacts`, `format.schema.*` |

Guides: [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md).
`journal.goat` now binds its verified declarations (#1291); `native/entry.c` remains
an SDK prototype, without extension invocation or a window. / Привязка
реализована в #1291, вызова и окна пока нет.

#1132: descriptor-only. Linux verifies real stub library build and parsed metadata; Windows is covered by hosted CI, not a local runtime test. / Пока лишь метаданные; Linux — сборка заглушки, Windows — CI, без исполнения расширения.

#1244: [§§8–9,65–66,107.2,108.1,108.3](https://github.com/kniazkov/g0at/issues/1010):
[module.json v2](../../../../docs/module-format-v2/module.schema.json) retains
journal declarations and exact profile facts; changing SO/DLL hash or
minimum API does not change mainHash, changing the declared count result or
effects does. `core.json` checks independent digests, unknown versions and
container refusal; `format.schema.*` checks generated schema. Metadata only;
no archive publication, loading or extension invocation. /
Только метаданные: общие объявления определяют mainHash, сведения о вариантах
не влияют на него; упаковка и проверка архивов — #1245/#1134.

| [#1245](https://github.com/kniazkov/g0at/issues/1245), [§§65–66,108](https://github.com/kniazkov/g0at/issues/1010) | Real journal SDK stub, deterministic .gbin v2 with all declared payloads, independent SHA/ZIP, native/resources coexist; no load/initializer (merge implemented in #1135). / Детерминированная упаковка, без исполнения. | `integration.module_cli.extensions`, `integration.module_cli.basic`, `core.json` |

| [#1134](https://github.com/kniazkov/g0at/issues/1134), [§§8–9,16,65](https://github.com/kniazkov/g0at/issues/1010) | All-profile CRC/SHA before graph execution; one immutable extension-only/mixed archive, exact bounded visits after buffer/file replacement. Foreign dependency modified with valid CRC fails before any initializer, no load/extract. / Неизменяемый снимок и целостность всех профилей до VM без извлечения/загрузки. | `integration.module_container`, `integration.module_cli.extensions` |

| [#1135](https://github.com/kniazkov/g0at/issues/1135), [§§8–9,15,65,107.2,108.1,108.3](https://github.com/kniazkov/g0at/issues/1010) | `journal` split into three profiles, all input permutations plus repeat give one function table and three intact bundles/revisions; incompatibilities rejected, pinned consumer unchanged, text/JSON inspect without loading. / Три профиля, одна таблица; конфликты отклонены, закреплённая зависимость прежняя, inspect без загрузки. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `integration.module_cli.extensions`, `integration.module_cli.resources` |

| [#1136](https://github.com/kniazkov/g0at/issues/1136), [§§3,5,8,65,107.1–107.2](https://github.com/kniazkov/g0at/issues/1010) | `journal` SDK stub in independently verified archive: 1/1, 1/2 and 2/2 select; min2/VM1 no match with diagnostic; absent minima fail closed, baseline/AVX2 ambiguity, independent groups, zero visits/no load. / Матрица ревизий, причины, неизвестные минимумы, неоднозначность и независимость групп; ноль извлечений/загрузок. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.extension_selection`, `integration.module_native` |

| [#1141](https://github.com/kniazkov/g0at/issues/1141), [§§5,8–9,65,104,106](https://github.com/kniazkov/g0at/issues/1010) | `journal` receiver observes exactly journal/badge/ink from the selected immutable snapshot, no load; two deliveries isolated, rollback and root substitution fail closed, concurrent leases retain directory until last use. / Извлечение только проверенного комплекта, независимость поставок, отмена и проверка корня, конкурентные владения; без загрузки кода. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.extension_bundle`, `core.extension_selection` |

| [#1142](https://github.com/kniazkov/g0at/issues/1142), [§§5–7,65,105.1,106.3](https://github.com/kniazkov/g0at/issues/1010) | Verified journal bytes + fake image receiver: shared counter A/B/A 1/2/3, independent VM-local 1/1/2, different delivery 1; one OPENING, stopped waiter and late stopped opener, active-call/dispose pins before one unload, checked failure and cleanup. / Один общий образ, локальные данные VM, отказ, остановка, владения вызова и деструктора; только стенд. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.extension_image_lifetime`, `core.extension_bundle` |

| [#1137](https://github.com/kniazkov/g0at/issues/1137), [§104](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7945367778) | One journal archive in all four policy/native combinations: pure output 3/resource, explicit on, invalid/missing value, -- boundary, unchanged bytes, transitive import, corrupt archive rejected; cold child inherits off; denied bundle receiver zero extraction/load. / Один архив в четырёх режимах, ресурсы и импорт, запрет наследуется; ноль извлечений и загрузок. Runtime call binding is still a sketch. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.unit`, `core.extension_bundle`, `integration.module_cli.extensions` |

| [#1291](https://github.com/kniazkov/g0at/issues/1291), [§65](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7949946382) | `journal.goat` local native() declarations now bind immutable exact module instance/group/key; real import/reexport/clone/flat, distinct modules, declared slash key, unknown path/raw export, catchable pending call; no load, rejects cross-VM proof/args, GC. / Точная привязка, переэкспорт, копирование, отказ чужого ключа и вызова, GC, ноль загрузок. Invocation remains pending. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.unit`, `integration.module_cli.extensions` |

| [#1292](https://github.com/kniazkov/g0at/issues/1292) | Policy-first callable/call check; exact module provenance, explicit synthetic host/API facts, independent groups, unknown minima, ambiguity, no receiver, rooted synchronous test call and cold VM isolation. Actual journal CLI reports reason without loading. / Общая проверка доступности, диагностические причины, тестовый обработчик с корнями GC, изоляция cold VM; реальной загрузки нет. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.unit`, `integration.module_cli.extensions` |

| [#1304](https://github.com/kniazkov/g0at/issues/1304) | Exact verified graph sidecar, explicit test receiver/table, query COLD/OPENING/READY/FAILED and copied cause, one shared image, independent equal-byte delivery/groups; drain pins before release, retry checked close; no VM attach/default receiver or extension invocation. / Отдельный владелец доставки, запрос состояния, первичная причина, общая загрузка и независимые поставки, закрепления и повтор очистки; без вызова расширения. | [EN](../../../../docs/module-format-v2/README.md), [RU](../../../../docs/module-format-v2/README.ru.md), `core.extension_image_lifetime`, `core.extension_namespace`, `core.extension_sxs` |
