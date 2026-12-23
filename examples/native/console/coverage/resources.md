# Module resources / Ресурсы модуля

| Specification | Scope | Example and verification |
| --- | --- | --- |
| [§§10, 12–14](https://github.com/kniazkov/g0at/issues/1010), [#1124](https://github.com/kniazkov/g0at/issues/1124) | Build-time portable index only / Только индекс при сборке | [EN](../../../../docs/book/en/modules.md#build-time-resource-discovery-goat-1124), [RU](../../../../docs/book/ru/modules.md#поиск-ресурсов-при-сборке-goat-1124), `integration.module_sources`: `"resources": "assets"` indexes `assets/fonts/Bold.ttf` as `fonts/Bold.ttf`. |
| [§§10, 14–15](https://github.com/kniazkov/g0at/issues/1010), [#1125](https://github.com/kniazkov/g0at/issues/1125) | ZIP packaging and identity / Упаковка и идентичность | [EN](../../../../docs/book/en/modules.md#resource-archives-goat-1125), [RU](../../../../docs/book/ru/modules.md#ресурсы-в-архиве-goat-1125), `integration.module_cli.resources`: `assets/ui/title.txt` and `data/ui/title.txt` hash alike if they contain identical bytes. |
| [§§15–17](https://github.com/kniazkov/g0at/issues/1010), [#1126](https://github.com/kniazkov/g0at/issues/1126) | Verification and compressed snapshot / Проверка и сжатый снимок | [EN](../../../../docs/book/en/modules.md#verified-resource-snapshots-goat-1126), [RU](../../../../docs/book/ru/modules.md#проверенный-снимок-ресурсов-goat-1126), `integration.module_container`, `integration.module_cli.resources`: a stale resource digest rejects load before any initializer output, and a validated snapshot survives replacement of the ZIP file. |
| [§§14–16, 65](https://github.com/kniazkov/g0at/issues/1010), [#1127](https://github.com/kniazkov/g0at/issues/1127) | Merge and pinned dependencies / Объединение и закреплённые зависимости | [EN](../../../../docs/book/en/modules.md#merging-resources-goat-1127), [RU](../../../../docs/book/ru/modules.md#объединение-ресурсов-goat-1127), `integration.module_cli.resources`: merge native and Stored archives in both orders, inspect name/digest pairs, reject changed names/bytes and a stale pinned dependency, retain old resource-less modules. |
| [§§17–18](https://github.com/kniazkov/g0at/issues/1010), [#1128](https://github.com/kniazkov/g0at/issues/1128) | Shared immutable cursor storage / Общий неизменяемый буфер | [EN](../../../../docs/book/en/modules.md#shared-open-resource-data-goat-1128), [RU](../../../../docs/book/ru/modules.md#общие-данные-открытого-ресурса-goat-1128), `integration.module_snapshot.resources`: first reader reads G, second reads Goat from offset zero, last close releases bytes, reopen after deletion. |
| [§§10–13, 17–18](https://github.com/kniazkov/g0at/issues/1010), [#1129](https://github.com/kniazkov/g0at/issues/1129) | Public read-only ByteStream / Публичный стрим только для чтения | [EN](../../../../docs/book/en/modules.md#opening-module-resources-goat-1129), [RU](../../../../docs/book/ru/modules.md#открытие-ресурсов-модуля-goat-1129), `integration.module_cli.resource-api`: application reads Journal, saved/re-exported library functions read Goat, callback reads Journal, no DLL/SO. |


Linux measurement on Foundry19: a GBIN with three compressed resources of
24 MiB each (74,450 bytes on disk), loaded with `goat ... --native off` in
three fresh processes while recording `wait4` peak RSS. The full-buffer loader
used 77,580–77,744 KiB; the streaming verifier used 5,620–5,784 KiB, near the
resource-less baseline of 5,604–5,768 KiB. These are measurements of one
compressible fixture, not a bound for incompressible archives.
