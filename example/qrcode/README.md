# QR codes in Goat

[По-русски](README.ru.md)

The [qrcode library](src/qrcode.goat) builds a QR Model 2 matrix and renders SVG.
The [qr command](qr.goat) parses arguments and writes the result. Both modules
are written in Goat and run with native generation disabled.

## Generate a code

Run these commands from the repository root with a build of Goat that supports
[`Process.current().arguments`](../../docs/book/en/appendix-e-launch-interfaces.md). Build the library
once and rebuild it when its sources change.

```sh
goat build example/qrcode/qrcode.gmod
goat run example/qrcode/qr.gmod -- -o goat.svg "https://github.com/kniazkov/g0at"
```

![QR code for the Goat repository](repository.svg)

The first `--` ends interpreter options. Quote the text as one argument.
Use a second `--` to encode text that starts with a dash.

```sh
goat run example/qrcode/qr.gmod -- -e H -s 10 -m 5 -o label.svg "Привет, Goat! 😀"
goat run example/qrcode/qr.gmod -- -- --help
goat run example/qrcode/qr.gmod -- --help
```

| Option | Default | Meaning |
| --- | --- | --- |
| `-o`, `--output` | `-` | Write SVG to stdout or replace the named file |
| `-e`, `--ecc` | `M` | Error correction level L, M, Q or H |
| `-s`, `--scale` | 8 | Positive integer pixels per module |
| `-m`, `--margin` | 4 | White border on each side, at least four modules |
| `-h`, `--help` | | Show usage |

The SVG width and height are both `(size + 2 * margin) * scale` pixels.
Invalid arguments and oversized payloads return status 2 before opening the file.
Output errors return status 1. Diagnostics go to stderr.

To reuse the compiled command, build the second module as well.

```sh
goat build example/qrcode/qr.gmod
goat run example/qrcode/modules/qr/1.0.gbin --module-dir example/qrcode/modules -- -o sku.svg SKU-19
```

## Use the library

Save this program as `label.goat` and run
`goat --module-dir example/qrcode/modules label.goat`.

```goat
const qr = import "qrcode@1.0";
const symbol = qr.encode("SKU-2026-0042", "Q");
println(symbol.size);
println(symbol.isDark(0, 0));
const file = open("label.svg", "wct");
try { file.write(symbol.toSvg(10, 4).toUtf8()); }
finally { file.close(); }
```

In a module descriptor, declare `"dependencies": { "qrcode": "1.0" }` and use
`import "qrcode"`. The library performs no file I/O.

- `encode(payload, level)` accepts a String or a ByteArray. The optional level defaults to `"M"`.
  Text uses one numeric, alphanumeric or byte segment. Non-ASCII text uses UTF-8 with ECI 26.
  A ByteArray is encoded as raw bytes. The encoder takes a snapshot of the data.
- The result exposes `version` (1–40), `level`, `mask` (0–7) and `size` in modules.
  `isDark(x, y)` uses zero-based coordinates from the top left, excluding the border.
- `toSvg(scale, margin)` returns a string using the same defaults as the CLI.
  It draws horizontal runs of dark modules without embedding the original text.

The encoder chooses the smallest version for the selected segment and level,
interleaves Reed–Solomon blocks and scores all eight masks. It does not split
mixed text into multiple segments. Large symbols take longer to encode in the VM.

The [integration test](../../test/qrcode.cmake) runs the library and command through
Goat. The [matrix tests](../../test/data/qrcode/tests.goat) use reference fingerprints
and require no external QR software.
