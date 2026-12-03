# lz5 command line

Reference for `programs/lz5`. The same options and exit codes apply to the 32-bit build.

## Usage

```
lz5 [options] [input [output]]
```

`input` and `output` are positional. With one name, an output file is derived only when
standard output is a terminal: `file` becomes `file.lz5` when compressing and `file.lz5`
becomes `file` when decompressing. When stdout is redirected or piped, the compressed or
decompressed data goes to stdout instead. With two names, the second is the exact output
path. `-` (or `stdin`/`stdout`) selects standard input or output; with neither name lz5
reads standard input and writes standard output.

## Options

| Option | Meaning |
|---|---|
| `-0` ... `-15` | compression level (default `-0`); levels above 15 act as 15 |
| `-d`, `--decompress`, `--uncompress` | decompress (default for a `.lz5` name) |
| `-z`, `--compress` | force compression, even for a `.lz5` input |
| `-t`, `--test` | decompress in memory and verify; write nothing |
| `-f`, `--force` | overwrite an existing output without asking |
| `--no-force` | undo a previous `-f` |
| `-c`, `--stdout`, `--to-stdout` | write to standard output |
| `-m`, `--multiple` | several input files, each to its automatic name |
| `-B#` | block size: 1..7 = 64 KB, 256 KB, 1 MB, 4 MB, 16 MB, 64 MB, 256 MB (default 4) |
| `-k`, `--keep` | accepted for xz/lzma compatibility; the source is always kept |
| `--no-frame-crc`, `--frame-crc` | do not store / store the frame checksum (stored by default) |
| `--content-size`, `--no-content-size` | store the original size in the frame header |
| `--[no-]sparse` | sparse output on files (default on; always off on stdout) |
| `-v`, `--verbose` | verbose messages |
| `-q`, `--quiet` | suppress warnings; `-qq` also suppresses errors |
| `-b` | benchmark the input files; `-i#` sets the iterations (1..9) |
| `-V`, `--version` | print the version and exit |
| `-h`, `-H` | short and long help |

`-d -f` copies data that is not an LZ5 frame through unchanged. `-t` never copies: a name
that is not an LZ5 frame is rejected.

## Files and safety

- **The output is never the input.** Writing to the same file is refused, also with `-f`,
  and also when the output is a symlink or hard link to the input, or when standard input
  is redirected from the output file. Detected by file identity (`st_dev`/`st_ino` on
  POSIX; volume serial and file index on Windows).
- **Writes are atomic.** A file output goes to a temporary in the same directory, is
  flushed, synced (`fsync`/`_commit`) and renamed into place. A failed, interrupted or
  killed run leaves at most a temporary file (`<output>.tmp.XXXXXX`), never a truncated
  file with the final name. On a signal the temporary is removed before the process exits.
- **Pipes are not durable.** With `-c`/stdout there is no temporary and no rename.
  A broken pipe ends with signal 13 (status 141).
- Without `-f`, an existing output is kept: lz5 asks only when stdin is a terminal;
  otherwise it refuses with exit 11. `-f` replaces it after the new output has been
  written successfully.
- `-t` and the special output name `null` (`nul` on Windows) write nothing and need no
  `-f`.

## Exit status

| Status | Meaning |
|---|---|
| 0 | success |
| 1 | a file could not be processed; usage error; refused to overwrite the input |
| 11, 12 | output exists and cannot be overwritten, or the user answered no |
| 13 | cannot open the output |
| 30-38 | compression setup, header, block or end-of-stream write error |
| 40-44 | frame header cannot be read (44: the data is not an LZ5 stream) |
| 50 | pass-through write error |
| 60-67 | decompression context, header or stream error (67: unfinished stream) |
| 69-75 | decoded-block write or sparse-seek error |
| 128 + signal | killed by a signal (130 Ctrl+C, 141 broken pipe) |

Codes 11-75 are the numbers the existing modes have always used; they are kept for
compatibility. The common c-ex commands (`a`, `x`, `info`, `bench`, `selftest`) added in
the next version use 0/1/2/3 as the family standard says, and leave these codes untouched
in the existing modes.
