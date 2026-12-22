# Console coverage: Linux libraries / Библиотеки Linux

| Spec / Спецификация | Guide / Руководство | Reproducible example / Стенд |
| --- | --- | --- |
| [#1010 §106.2–106.3](https://github.com/kniazkov/g0at/issues/1010#issuecomment-7947036106), [#1140](https://github.com/kniazkov/g0at/issues/1140) | [EN](../research/linux-loader/README.md), [RU](../research/linux-loader/README.ru.md) | [check.sh](../research/linux-loader/check.sh), `extension.linux-loader`: A/B/A `1111,2221,1112` under glibc `dlmopen`; `1111,2112,1113` under both plain loaders. |
| [#1010 §105.1, §106.3](https://github.com/kniazkov/g0at/issues/1010) | [Measured limits and ownership](../research/linux-loader/README.md#measured-on-foundry19) | [probe.c](../research/linux-loader/probe.c): adjacent and late dependencies, identical bytes, TLS and libc, active thread during A unload, reusable capacity, missing dependency. |

Standalone ELF-loader research only. Goat `loader` mode and Windows #1139
are not implemented or tested here. / Только отдельный стенд ELF. Режим Goat
`loader` и Windows #1139 здесь не реализованы и не проверены.
