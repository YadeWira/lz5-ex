# lz5 command line

Reference for `programs/lz5`. The same options and exit codes apply to the 32-bit build.
`lz5cat` and `unlz5` keep their historical behaviour.

## Commands

| Command | What it does |
|---|---|
| `lz5 a FILE...` | compress (alias of `-z`) |
| `lz5 x FILE...` | decompress (alias of `-d`) |
| `lz5 t FILE...` | decode and verify in memory; write nothing, whatever the file names |
| `lz5 list FILE...` | one line per frame: original size if stored, compressed size, block size, CRC |
| `lz5 info FILE...` | describe a file; `not an LZ5 stream` with exit 0 |
| `lz5 bench FILE...` | measure compression and decompression on this machine |
| `lz5 selftest` | in-memory block, HC and frame round trips |
| `lz5 --version`, `-V` | version, compiler, system and architecture |
| `lz5 --help`, `-h` | general help; `lz5 a --help` for one command |

The first bare argument equal to a command is the command; a file with that name is
`./a` or comes after `--`. Options may precede it, but a value given as a separate
argument (for example `-o out`) ends the search, so put the command first in that case.

`a` and `x` take one name (automatic output), two names (`INPUT OUTPUT`), or several
with `-m`. A third positional without `-m` is a usage error. `list` and `info` accept
`--json`.

## Options

| Option | Meaning |
|---|---|
| `-0` ... `-15` | compression level (default `-0`); above 15 acts as 15 |
| `-d`, `--decompress`, `--uncompress` | decompress (default for a `.lz5` name) |
| `-z`, `--compress` | force compression, even for a `.lz5` input |
| `-t`, `--test` | decode and verify; write nothing (`-o` and `--output-dir` are refused) |
| `-f`, `--force` | overwrite an existing output; `--no-force` undoes it |
| `-o FILE` | exact output path (value separate or with `=`, never glued) |
| `--output-dir=DIR` | put automatic output names inside `DIR` |
| `-c`, `--stdout`, `--to-stdout` | write to standard output |
| `-m`, `--multiple` | several input files, each to its automatic name |
| `-B#` | block size 1..7 = 64 KB, 256 KB, 1 MB, 4 MB (default), 16 MB, 64 MB, 256 MB |
| `--no-frame-crc`, `--frame-crc` | do not store / store the frame checksum (stored by default) |
| `--content-size`, `--no-content-size` | store the original size in the frame header |
| `--[no-]sparse` | sparse output on files (default on; always off on stdout) |
| `--verify`, `--no-verify` | verify compression before publishing (default on for file outputs) |
| `--verify-max=SIZE` | limit for `--verify` with `--stdout` (default 64 MB) |
| `--max-output=SIZE` | stop decoding above SIZE bytes (all frames together; a declared content size is refused before decoding) |
| `--max-memory=SIZE` | refuse a frame whose block size exceeds SIZE (every frame, also from stdin) |
| `-n`, `--dry-run` | show what would be done, write nothing |
| `--clean-temps` | remove this program's temporaries older than one hour whose process is gone |
| `--no-sync` | skip `fsync`/`_commit` and the directory sync |
| `--color=auto\|always\|never` | colour for errors and results (auto: TTY, not `NO_COLOR`, not `TERM=dumb`) |
| `--progress=auto\|always\|never`, `--no-progress` | progress on stderr: bar with percentage and ETA on a terminal, plain spaced lines when redirected (auto: TTY only) |
| `--json` | JSON lines for `list` and `info` |
| `-v`, `--verbose` | verbose messages |
| `-q`, `--quiet` | suppress warnings; `-qq` also suppresses errors |
| `-b` | benchmark the input files; `-i#` sets the iterations (1..9) |
| `-V`, `--version` | version and build information |
| `-h`, `-H` | short and long help |

Sizes accept `K`, `M`, `G` (1024-based). Values of the new options take `=` or a space;
glued forms are refused. Upstream flags keep their glued forms (`-19`, `-B4`, `-i3`).

## Output names and pipes

`-o` sets the exact path and cannot be combined with `-m`. Without it, and with
`--output-dir`, an automatic name is built inside that directory. Without either, an
automatic name is used only when standard output is a terminal (`file` → `file.lz5`,
`file.lz5` → `file`); when stdout is redirected or piped, the data goes to stdout. `-` (or
`stdin`/`stdout`) selects standard input or output.

## What `a`, `x` and `t` guarantee

- **`a` verifies before publishing** a file output: it decodes its own temporary and
  compares it with the source, and only renames it into place if they match. The source
  must be a seekable file; with `--stdout` verification is off unless `--verify` is given,
  in which case the output is buffered up to `--verify-max` (or exit 2 if it does not fit).
  `--no-verify` disables it.
- **`x` and `t` check what the frame can prove**, on every frame of the stream (also
  from stdin, after another frame and after a skippable frame): the declared content
  size against `--max-output` and the block size against `--max-memory` before
  decoding, then the decode, then the XXH32 content checksum when the frame carries
  it. A match with offset 0, a frame version other than 1, a wrong header checksum
  and a skippable area that ends past the end of the file are all rejected.
- **Output = input is refused even with `-f`**, by path, symlink, hard link, or stdin
  redirected from the output.
- **Atomic writes**: a temporary in the same directory, `fsync`/`_commit`, `rename` into
  place, and a directory sync. A failed or interrupted run leaves at most a
  `<output>.lz5tmp.<pid>.XXXXXX`; the final name is never truncated. Signals, closing
  the console window and a file size limit remove the temporary. A destination name
  too long to take the suffix gets `.lz5tmp.<pid>.XXXXXX` in its directory.
- **An existing output is never replaced without `-f`**: the temporary is linked into
  place only if the name does not exist, so a file that appears meanwhile is kept
  (exit 11). With `-f` the mode of the file being replaced is kept. A symlink
  destination is written next to its target, so the link stays valid; a dangling link
  is written through. On Windows the link is always written through, so that write
  is not atomic.
- **`t` never writes**: `-o`, `--output-dir` and `-c`/`--stdout` are refused, `t -m`
  tests any file name, and `t -n` still verifies.
- **`list` and `info` need a readable file**: a read error (a directory, for one) is
  an error.
- **A FIFO or a device as input** cannot be read twice: the default verification of `a`
  is skipped with a notice instead of waiting forever.
- **Several files**: a failure does not stop the run; it continues and exits 1 at the end.
  An empty file is valid; a directory as input, or a missing input, is an error.

## Exit status

| Status | Meaning |
|---|---|
| 0 | success |
| 1 | a file could not be processed, a usage error in the legacy syntax, or the output is the input |
| 2 | usage error of the common commands (`a`, `x`, `t`, `list`, `info`, `bench`, `selftest`) |
| 3 | an internal error or a failed `selftest` (`This is a bug in lz5 ...`) |
| 11, 12 | an existing output was kept |
| 13 | cannot open the output |
| 30-38 | compression setup, header, block or end-of-stream write error |
| 40-44 | frame header cannot be read (44: the data is not an LZ5 stream) |
| 50 | pass-through write error |
| 60-67 | decompression context, header or stream error (67: unfinished stream) |
| 69-75 | decoded-block write or sparse-seek error |
| 128 + signal | killed by a signal (130 Ctrl+C, 141 broken pipe) |

The numeric codes 11-75 are the ones the existing modes have always used; they are kept in
the legacy syntax and in the `a`/`x`/`t` aliases so that scripts do not change. Usage errors
of the new commands use 2, and internal errors 3.

## Determinism and threads

There is no multithreading: the same input, level and pointer size produce the same bytes.
32-bit and 64-bit builds may choose different matches; both are valid and interoperable.

## Examples

```sh
lz5 a -9 file                      # file.lz5
lz5 x file.lz5                     # file
lz5 t file.lz5                     # verify, write nothing
lz5 list --json file.lz5           # one JSON object per frame
lz5 info /etc/hostname             # "not an LZ5 stream", exit 0
lz5 a -o out.lz5 file              # exact output
lz5 a -m --output-dir out a b      # out/a.lz5, out/b.lz5
tar cf - dir | lz5 -12 > dir.lz5   # pipes
lz5 selftest                       # in-memory round trips
```
