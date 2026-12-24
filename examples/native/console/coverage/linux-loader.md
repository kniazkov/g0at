# Console coverage: Linux libraries / Библиотеки Linux

| Spec / Спецификация | Guide / Руководство | Reproducible example / Стенд |
| --- | --- | --- |
| [#1010 §106.2–106.3](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947036106), [#1140](https://github.com/kniazkov/g0at/issues/1140) | [EN](../research/linux-loader/README.md), [RU](../research/linux-loader/README.ru.md) | [check.sh](../research/linux-loader/check.sh), `extension.linux-loader`: A/B/A `1111,2221,1112` under glibc `dlmopen`; `1111,2112,1113` under both plain loaders. |
| [#1010 §105.1, §106.3](https://github.com/kniazkov/g0at/issues/1010) | [Measured limits and ownership](../research/linux-loader/README.md#measured-on-foundry19) | [probe.c](../research/linux-loader/probe.c): adjacent and late dependencies, identical bytes, TLS and libc, active thread during A unload, reusable capacity, missing dependency. |

Standalone ELF-loader research only. Goat `loader` mode and Windows #1139
are not implemented or tested here. / Только отдельный стенд ELF. Режим Goat
`loader` и Windows #1139 здесь не реализованы и не проверены.

| Spec / Спецификация | Guide / Руководство | Reproducible example / Стенд |
| --- | --- | --- |
| [#1266](https://github.com/kniazkov/g0at/issues/1266), §106.2–106.3 | [EN](../research/linux-loader/qualification.md), [RU](../research/linux-loader/qualification.ru.md) | `core.extension_elf_graph` portable synthetic ELF32/64 + verified GBIN leases; `core.extension_elf_real` builds actual SDK journal/badge/ink chains A, B, identical A and proves no constructor executes. Qualification only, actual namespace loading #1267. / Только проверка без загрузки. |

| Spec / Спецификация | Guide / Руководство | Reproducible example / Стенд |
| --- | --- | --- |
| [#1267](https://github.com/kniazkov/g0at/issues/1267), §105.1, §106.2–106.3 | [EN](../research/linux-loader/namespace.md), [RU](../research/linux-loader/namespace.ru.md) | `core.extension_namespace`: real SDK A/B/A, reverse, same bytes, shared groups/deferred cleanup, active callback and simultaneous first calls, foreign path and wrong delivery denial, capacity/reopen. Actual glibc namespace receiver; no public VM/graphics yet. / Реальный получатель glibc; публичная VM/окна позже. |
