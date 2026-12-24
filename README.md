# lz5-ex

**The extended line of [LZ5]**: the LZ5 1.5.x code base, kept alive and made faster,
with the original API and the original block and frame formats unchanged. Lossless.

| Component | Status |
|---|---|
| CI | [![CI][ciBadge]][ciLink] |
| Latest release | [![Release][relBadge]][relLink] |

```sh
lz5 -9 file            # -> file.lz5
lz5 -d file.lz5        # -> file
```

The same `LZ5_*` functions, header names and `liblz5.so.1` as LZ5 1.5.0: a program built
against it links against lz5-ex unchanged. Streams interchange with LZ5 1.5.0 in both
directions, and every stream any version of lz5-ex wrote still decodes. On Silesia, 1.5.8
is faster than LZ5 1.5.0 at all 16 levels, with the same or smaller output.

The common c-ex command line is included: `a`, `x`, `t`, `list`, `info`, `bench` and
`selftest`, with `-o`, `--output-dir`, verification before publishing and the existing
flags unchanged. Documentation is in the [wiki].

## What this line adds

- **Drop-in compatible.** Same functions, signatures, headers and shared-library name; the
  block and frame formats are untouched.
- **Faster at every level** than LZ5 1.5.0 on Silesia: compression from 3% (`-11`) to 21%
  (`-5`) faster, decompression from 17% (`-2`) to 90% (`-15`) faster. Levels 0-3 got
  faster in 1.5.5 without changing a byte of output.
- **Same or smaller output at every level**, up to 2.5% smaller (`-4`/`-6`), at unchanged
  decode speed.
- **Safer.** Buffer overruns and over-reads inherited from 1.5.0, and the memory-safety bugs
  found since, are fixed and covered by the regression suite, including a decoder fuzzer.
- **Safe writes** (since 1.5.6). The output is written to a temporary file in the same
  directory, synced and renamed into place, so an interrupted or failed run never leaves a
  truncated `.lz5`. Writing over the input is refused even with `-f`, also through a
  symlink or hard link. `a` decodes its own output and compares it with the source before
  publishing it.
- **Ready-made binaries** for Linux, macOS and Windows on the [releases] page, built and
  tested by the release workflow before they are attached.

## Compatibility

The format and the API are LZ5 1.5.0's:

| Item | Guarantee |
|---|---|
| Block and frame format | Unchanged; lz5-ex and LZ5 1.5.0 read each other's streams at every level |
| C API / ABI | Same `LZ5_*` functions, headers, and `liblz5.so.1` |
| Older streams | **Every stream any version of lz5-ex wrote still decodes**; LZ5 1.5.0 streams too |
| Damaged input | Rejected with a non-zero status; the safe decoder never trusts a length or a match offset |

The compressed bytes may differ from 1.5.0's: a different parser may pick different matches.
The output is the same size or smaller over a corpus (a single file can be slightly larger).
There is no multithreading: the same input, level and pointer size give the same bytes.
32-bit and 64-bit builds may choose different matches, and both are valid and interoperable.
Details in [Compatibility and format][wCompat].

## Install

Release archives, one executable each and no external dependencies, plus `SHA256SUMS`:

- `lz5-ex-<version>-linux-x86_64.tar.gz`, `-linux-i386.tar.gz`, `-linux-arm64.tar.gz`
- `lz5-ex-<version>-macos-arm64.tar.gz`
- `lz5-ex-<version>-windows-x64.zip`, `-windows-x86.zip`

Download the archive and `SHA256SUMS` into the same directory, then:

```sh
sha256sum -c --ignore-missing SHA256SUMS
tar xzf lz5-ex-1.5.8-linux-x86_64.tar.gz
lz5-ex-1.5.8-linux-x86_64/lz5 -V
```

On macOS, `shasum -a 256 -c --ignore-missing SHA256SUMS` checks the hash, and the
downloaded binary is quarantined; after checking it:
`xattr -d com.apple.quarantine lz5-ex-1.5.8-macos-arm64/lz5`. On Windows, unzip and run
`lz5.exe`.
See [Installing][wInstall].

## Using lz5

| Command | What it does |
|---|---|
| `lz5 FILE [OUT]` | compress to `FILE.lz5` (or `OUT`); level `-0` (default) |
| `lz5 -0` ... `-15` | compression level; higher is smaller and slower |
| `lz5 -d FILE[.lz5]` | decompress; `-z` forces compression |
| `lz5 -t FILE` | decompress in memory and verify; write nothing |
| `lz5 -c FILE` | write to standard output; `-` (or `stdin`/`stdout`) for pipes |
| `lz5 -m FILE...` | several files, each to its automatic name |
| `lz5 -B#` | block size 1..7 = 64 KB, 256 KB, 1 MB, 4 MB, 16 MB, 64 MB, 256 MB |
| `--no-frame-crc` | do not store the frame checksum (it is on by default) |
| `--content-size` | store the original size in the frame header |
| `--[no-]sparse` | sparse output on files (default on) |
| `lz5 -f` | overwrite an existing output; never the input itself |
| `lz5 -V`, `-h`/`-H` | version, short/long help |
| `lz5 a` / `x` / `t` | compress / decompress / verify (aliases of `-z`/`-d`/`-t`) |
| `lz5 list` / `info` / `bench` / `selftest` | frames, description, benchmark, self test |
| `-o FILE`, `--output-dir=DIR`, `-n/--dry-run` | exact output, output directory, dry run |
| `--verify/--no-verify`, `--max-output`, `--max-memory` | verification and decode limits |
| `--clean-temps`, `--no-sync`, `--json`, `--color`, `--progress` | temporaries, sync, JSON and presentation |

With one name and standard output a terminal, the output is `FILE.lz5`; when stdout is
redirected or piped, lz5 writes the frame to stdout (`lz5 f | ...`). Use two names or `-m`
in scripts. Without `-f` an existing output is kept: lz5 asks only when stdin is a
terminal, and otherwise refuses (exit 11). `lz5 -d -f` copies data that is not an LZ5
frame through unchanged (`-t` never does). `a` verifies its own output against the source
before publishing it. Exit status: 0 success; 1 a file could not be processed or a usage
error; the specific numeric codes of the existing modes are documented in
[doc/CLI.md](doc/CLI.md); 128 + the signal when killed, including 141 on a broken pipe.
See [Using lz5][wUsing].

## Benchmarks

Silesia corpus (211,938,580 bytes), one core, compared level by level with LZ5 1.5.0:

|  | lz5-ex | | | compared with LZ5 1.5.0 | | |
| :---- | ---: | ---: | ---: | ---: | ---: | ---: |
| **Level** | **Size** | **Compression** | **Decompression** | **Size** | **Compression** | **Decompression** |
| `-0` (default) | 41.62% | 235 MB/s | 1125 MB/s | same | 5% faster | 68% faster |
| `-1` | 53.42% | 614 MB/s | 1856 MB/s | 0.3% smaller | 19% faster | 20% faster |
| `-2` | 48.29% | 486 MB/s | 1646 MB/s | 1.7% smaller | 14% faster | 17% faster |
| `-3` | 44.76% | 352 MB/s | 1506 MB/s | 0.7% smaller | 11% faster | 27% faster |
| `-4` | 39.80% | 183 MB/s | 1252 MB/s | 2.5% smaller | 7% faster | 31% faster |
| `-5` | 39.11% | 147 MB/s | 1187 MB/s | 1.9% smaller | 21% faster | 50% faster |
| `-6` | 37.05% | 55 MB/s | 1306 MB/s | 2.5% smaller | 12% faster | 38% faster |
| `-7` | 36.30% | 49 MB/s | 1250 MB/s | 2.4% smaller | 9% faster | 39% faster |
| `-8` | 35.95% | 45 MB/s | 1234 MB/s | 2.3% smaller | 8% faster | 49% faster |
| `-9` | 34.32% | 29 MB/s | 1262 MB/s | 2.0% smaller | 6% faster | 58% faster |
| `-10` | 33.45% | 22 MB/s | 1298 MB/s | 1.9% smaller | 7% faster | 68% faster |
| `-11` | 33.45% | 15 MB/s | 1179 MB/s | 0.2% smaller | 3% faster | 54% faster |
| `-12` | 32.79% | 11 MB/s | 1203 MB/s | same | 4% faster | 60% faster |
| `-13` | 32.12% | 6.9 MB/s | 1280 MB/s | same | 7% faster | 69% faster |
| `-14` | 31.11% | 4.8 MB/s | 1320 MB/s | same | 5% faster | 86% faster |
| `-15` | 30.95% | 2.2 MB/s | 1345 MB/s | same | 7% faster | 90% faster |

**Size** is compressed bytes as a percentage of the original; **compression** and
**decompression** are MB of original data per second on one core. The last three columns
compare lz5-ex with LZ5 1.5.0 at the same level.

Measured on the [Silesia corpus](http://sun.aei.polsl.pl/~sdeor/index.php?page=silesia)
(211,938,580 bytes of mixed files) with [lzbench](https://github.com/inikep/lzbench) 2.4.1,
one core of an Intel Xeon E5-2697A v4 @ 2.60 GHz, GCC 14.2.0, November 2026. LZ5 1.5.0 ran
in the same harness, interleaved level by level (three rounds, median speed). The figures
are from lz5-ex 1.5.5; levels 4-15 and the decoder loop are unchanged since 1.5.2, and the
compressed bytes are unchanged up to 1.5.8. Other
compressors, per-level 1.5.0 figures and the scripts are in [Benchmarks][wBench].

## Library

```c
#include "lz5hc.h"
int n = LZ5_compress_HC(src, dst, srcSize, LZ5_compressBound(srcSize), 9);
int m = LZ5_decompress_safe(dst, out, n, srcSize);   /* negative on damaged input */
```

The block, HC, streaming and frame APIs are LZ5 1.5.0's. Full reference, threads and error
handling in [Library API][wAPI].

## Safety and robustness

| Case | What lz5-ex does |
|---|---|
| Corrupt or truncated frame | rejected with a non-zero exit; no crash, no out-of-bounds access |
| Damaged input fuzzing | `tests/test_decode_fuzz` under ASan+UBSan in CI |
| Interrupted write (Ctrl+C, disk full, kill) | at most a temporary file is left; the final name is never truncated (since 1.5.6) |
| Output is the input (same name, symlink, hard link, stdin redirect) | refused with exit 1, also with `-f` (since 1.5.6) |
| Frame checksum | stored by default and checked by `-t` and `-d` |
| Decode limits | `--max-memory` and `--max-output` are checked on every frame, also from stdin and after a skippable frame (since 1.5.7) |
| `t` | verifies and writes nothing: it refuses `-o` and `--output-dir`, and `t -m` tests any file name (since 1.5.7) |
| Existing output without `-f` | never replaced, whatever the timing; a symlink destination is written next to its target (since 1.5.7) |

What it does not do: repair a damaged stream, authenticate its origin, or encrypt anything.
The block API needs no allocation and the library has no threads and no global state; the
HC and frame APIs allocate their own tables and contexts. Where to report a bug and what to
include: [FAQ][wFAQ]. Details in [Safety and robustness][wSafe].

## Building

A C99 compiler and `make`; no external dependencies.

```sh
make all                               # lib/liblz5.{a,so} and programs/lz5
make -C tests test                     # regression, streaming, decoder fuzzer, bounds
bash tests/test_cli.sh programs/lz5    # every command-line option
make -C programs lz5_32                # 32-bit build, when the toolchain has -m32
```

`make -C tests test MOREFLAGS="-g -fsanitize=address,undefined"` runs the same tests under
the sanitizers. Cross builds for ARM64 use `aarch64-linux-gnu-gcc` as in CI. See
[Building][wBuild] and [Testing][wTest].

## License

The library (`lib/`) is BSD 2-clause; the command-line tools (`programs/`) are GPLv2. See
`lib/LICENSE` and `programs/COPYING`. The formats are specified in
[lz5_Block_format.md](lz5_Block_format.md) and [lz5_Frame_format.md](lz5_Frame_format.md).

LZ5 was created by Przemysław Skibiński from LZ4 by Yann Collet. It was later renamed and
continued as [Lizard](https://github.com/inikep/lizard), with a different format; lz5-ex
stays on the LZ5 format and API. The original LZ5 introduction and its 2015 benchmark are
kept on the wiki's [History][wHistory] page.

[LZ5]: https://github.com/inikep/lz5
[releases]: https://github.com/YadeWira/lz5-ex/releases
[ciBadge]: https://github.com/YadeWira/lz5-ex/actions/workflows/ci.yml/badge.svg "Continuous Integration"
[ciLink]: https://github.com/YadeWira/lz5-ex/actions/workflows/ci.yml
[relBadge]: https://img.shields.io/github/v/release/YadeWira/lz5-ex "Latest release"
[relLink]: https://github.com/YadeWira/lz5-ex/releases/latest
[wiki]: https://github.com/YadeWira/lz5-ex/wiki
[wInstall]: https://github.com/YadeWira/lz5-ex/wiki/Installing
[wUsing]: https://github.com/YadeWira/lz5-ex/wiki/Using-lz5
[wAPI]: https://github.com/YadeWira/lz5-ex/wiki/Library-API
[wCompat]: https://github.com/YadeWira/lz5-ex/wiki/Compatibility-and-format
[wBench]: https://github.com/YadeWira/lz5-ex/wiki/Benchmarks
[wSafe]: https://github.com/YadeWira/lz5-ex/wiki/Safety-and-robustness
[wBuild]: https://github.com/YadeWira/lz5-ex/wiki/Building
[wTest]: https://github.com/YadeWira/lz5-ex/wiki/Testing
[wFAQ]: https://github.com/YadeWira/lz5-ex/wiki/FAQ
[wHistory]: https://github.com/YadeWira/lz5-ex/wiki/History
