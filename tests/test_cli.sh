#!/bin/bash
# Command line test: every option of the lz5 program, one at a time.
#
# Each check runs the program the way a user would and looks at what matters:
# the exit code, the round trip, the bytes of the frame header, or the files
# left behind. It needs only bash and the usual POSIX tools, so it runs on
# Linux, macOS and Windows (Git Bash), against any build of the program.
#
# Usage:
#   ./test_cli.sh [path-to-lz5]        (default: ../programs/lz5)
#
# Checks that need a terminal (the console guard, automatic output names) run
# only where util-linux `script` is available, i.e. on Linux.

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
LZ5="${1:-$HERE/../programs/lz5}"
if [ ! -x "$LZ5" ] && [ -x "$LZ5.exe" ]; then LZ5="$LZ5.exe"; fi
if [ ! -x "$LZ5" ]; then
    echo "usage: $0 [path-to-lz5]" >&2
    exit 2
fi
LZ5=$(cd "$(dirname "$LZ5")" && pwd)/$(basename "$LZ5")

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cd "$TMP" || exit 2

pass=0
fail=0
ok()  { pass=$((pass+1)); }
bad() { fail=$((fail+1)); echo "FAIL: $*"; }
# check <description> <command...>: the command must succeed
check() { local d="$1"; shift; if "$@"; then ok; else bad "$d"; fi; }
# refuse <description> <command...>: the command must fail
refuse() { local d="$1"; shift; if "$@" >/dev/null 2>&1; then bad "$d (should have failed)"; else ok; fi; }
# byte <file> <offset>: one byte of a file, as two lowercase hex digits
byte() { od -An -tx1 -j "$2" -N1 "$1" | tr -d ' \n'; }
# same <a> <b>: both files exist and are identical
same() { [ -f "$1" ] && [ -f "$2" ] && cmp -s "$1" "$2"; }

# --- test data ---
yes "lz5-ex command line test, a line that repeats" | head -c 1500000 > text
head -c 300000 /dev/urandom > rand
{ head -c 100000 /dev/urandom; head -c 2000000 /dev/zero; head -c 100000 /dev/urandom; } > holes
: > empty

echo "binary: $("$LZ5" -V 2>&1 | head -1)"

# --- information: -V --version -h -H ---
check "-V prints the version"      sh -c '"$0" -V 2>&1 | grep -q "LZ5 command line interface"' "$LZ5"
check "--version prints it too"    sh -c '"$0" --version 2>&1 | grep -q "LZ5 command line interface"' "$LZ5"
check "-h prints the usage"        sh -c '"$0" -h 2>&1 | grep -q "Usage"' "$LZ5"
check "-H prints the long help"    sh -c '"$0" -H 2>&1 | grep -q "Advanced comment"' "$LZ5"
refuse "an unknown option is rejected"       "$LZ5" -Y text out
refuse "a missing input file is an error"    "$LZ5" no-such-file out

# --- every level, both directions; levels above 15 act as 15 ---
for lvl in 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
    for f in text rand holes empty; do
        "$LZ5" -q -f -$lvl "$f" c.lz5 && "$LZ5" -q -f -d c.lz5 d
        check "level $lvl round trip ($f)" same d "$f"
    done
done
"$LZ5" -q -f -15 text c15.lz5
"$LZ5" -q -f -16 text c16.lz5
check "-16 compresses like -15"    same c15.lz5 c16.lz5
"$LZ5" -q -f text c0.lz5
"$LZ5" -q -f -0 text c00.lz5
check "the default level is -0"    same c0.lz5 c00.lz5

# --- -z -d --compress --decompress --uncompress, and the .lz5 extension ---
"$LZ5" -q -f text t.lz5
"$LZ5" -q -f -z t.lz5 tt.lz5 && "$LZ5" -q -f -d tt.lz5 t2.lz5
check "-z compresses even a .lz5 input"            same t2.lz5 t.lz5
"$LZ5" -q -f --compress t.lz5 tt2.lz5
check "--compress is -z"                           same tt2.lz5 tt.lz5
cp t.lz5 noext
"$LZ5" -q -f -d noext a.out
check "-d decodes a file without .lz5"             same a.out text
"$LZ5" -q -f --decompress noext b.out
check "--decompress is -d"                         same b.out text
"$LZ5" -q -f --uncompress noext c.out
check "--uncompress is -d"                         same c.out text
refuse "-d rejects data that is not lz5"           "$LZ5" -q -d text x.out
"$LZ5" -q -f -d text x.out
check "-d -f copies data that is not lz5 through"  same x.out text
refuse "-t rejects data that is not lz5"           "$LZ5" -q -t text
refuse "-t -f rejects it too"                      "$LZ5" -q -f -t text

# --- -t --test ---
check "-t accepts a good frame"           "$LZ5" -q -t t.lz5
check "--test accepts a good frame"       "$LZ5" -q --test t.lz5
cp t.lz5 trunc.lz5
head -c $(( $(wc -c < t.lz5) - 10 )) t.lz5 > trunc.lz5
refuse "-t rejects a truncated frame"     "$LZ5" -q -t trunc.lz5
refuse "-d rejects a truncated frame"     "$LZ5" -q -f -d trunc.lz5 x.out
check "a failed decode keeps the existing output intact" same x.out text
refuse "-d rejects a truncated frame to a new name" "$LZ5" -q -f -d trunc.lz5 no.out
check "a failed decode leaves no new output file" sh -c '! ls no.out 2>/dev/null'
check "-t writes no file"                 sh -c '! ls t 2>/dev/null'

# --- output safety: never write over the input; writes are atomic ---
cp text safe.src
refuse "-f refuses to overwrite its input"       "$LZ5" -q -f safe.src safe.src
check "... and the input is intact"              same safe.src text
if ln -s safe.src safe.link 2>/dev/null && [ -L safe.link ]; then
    refuse "-f refuses a symlink to the input"   "$LZ5" -q -f safe.src safe.link
    check "... and the symlink is untouched"     same safe.link text
fi
ln safe.src safe.hard
refuse "-f refuses a hard link to the input"     "$LZ5" -q -f safe.src safe.hard
check "... and the hard link is untouched"       same safe.hard text
cp text safe.in
refuse "-f refuses stdin redirected from the output" sh -c '"$0" -q -f - safe.in < safe.in' "$LZ5"
check "... and the redirected file is intact"    same safe.in text

# --- -c --stdout --to-stdout, '-', stdin, stdout, null ---
"$LZ5" -c text > s.lz5;  "$LZ5" -d -c s.lz5 > s.out
check "-c writes to standard output"        same s.out text
"$LZ5" --stdout text > s2.lz5
check "--stdout is -c"                      same s2.lz5 s.lz5
"$LZ5" --to-stdout text > s3.lz5
check "--to-stdout is -c"                   same s3.lz5 s.lz5
"$LZ5" - - < text > p.lz5; "$LZ5" -d - - < p.lz5 > p.out
check "'-' reads stdin and writes stdout"   same p.out text
"$LZ5" stdin stdout < text > n.lz5; "$LZ5" -d stdin stdout < n.lz5 > n.out
check "'stdin' and 'stdout' names"          same n.out text
cat text | "$LZ5" | "$LZ5" -d > pipe.out
check "pure pipe mode"                      same pipe.out text
check "'null' discards the output"          "$LZ5" -q text null
check "'null' after -d tests the frame"     "$LZ5" -q -d t.lz5 null
check "'null' leaves no file named null"    sh -c '! ls null 2>/dev/null'
check "'null' needs no -f and asks nothing" sh -c '"$0" text null < /dev/null 2>/dev/null' "$LZ5"

# --- -f --force --no-force, and the overwrite question ---
echo old > o.lz5
refuse "an existing file is kept with -q"   "$LZ5" -q text o.lz5
check "... and not changed"                 sh -c 'test "$(cat o.lz5)" = old'
refuse "an existing file is refused without a terminal" sh -c '"$0" text o.lz5 </dev/null' "$LZ5"
check "... and not changed"                 sh -c 'test "$(cat o.lz5)" = old'
refuse "... even when y is piped"           sh -c 'printf "y\n" | "$0" text o.lz5' "$LZ5"
check "... and still not changed"           sh -c 'test "$(cat o.lz5)" = old'
echo old > o.lz5
"$LZ5" -q -f text o.lz5 < /dev/null
check "-f overwrites without asking"        same o.lz5 c0.lz5
echo old > o.lz5
"$LZ5" -q --force text o.lz5 < /dev/null
check "--force is -f"                       same o.lz5 c0.lz5
echo old > o.lz5
refuse "--no-force undoes -f"               "$LZ5" -q -f --no-force text o.lz5
echo old > o.lz5
refuse "the question is not asked when the data comes from stdin" sh -c '"$0" -q - o.lz5 < text' "$LZ5"

# --- -k --keep: the source file always stays ---
cp text k.src
"$LZ5" -q -f -k k.src k.lz5
check "-k keeps the source"        same k.src text
"$LZ5" -q -f --keep k.src k2.lz5
check "--keep keeps the source"    same k.src text
"$LZ5" -q -f k.src k3.lz5
check "the source stays without -k"  same k.src text

# --- -v --verbose -q --quiet ---
check "-v shows the version banner"        sh -c '"$0" -v -f text v.lz5 2>&1 | grep -q "LZ5 command line interface"' "$LZ5"
check "--verbose is -v"                    sh -c '"$0" --verbose -f text v.lz5 2>&1 | grep -q "LZ5 command line interface"' "$LZ5"
check "the default level reports the ratio" sh -c '"$0" -f text v.lz5 2>&1 | grep -q "Compressed"' "$LZ5"
check "-q hides the ratio"                 sh -c 'test -z "$("$0" -q -f text v.lz5 2>&1)"' "$LZ5"
check "--quiet is -q"                      sh -c 'test -z "$("$0" --quiet -f text v.lz5 2>&1)"' "$LZ5"
check "-q still shows errors"              sh -c '"$0" -q no-such-file v.lz5 2>&1 | grep -q .' "$LZ5"
check "-qq hides errors too"               sh -c 'test -z "$("$0" -qq no-such-file v.lz5 2>&1)"' "$LZ5"
refuse "-qq still fails on an error"       "$LZ5" -qq no-such-file v.lz5

# --- -m --multiple ---
cp text m1; cp rand m2; cp holes m3
"$LZ5" -q -f -m m1 m2 m3
check "-m names each output after its input"  sh -c 'test -f m1.lz5 && test -f m2.lz5 && test -f m3.lz5'
refuse "-m without a file name is an error"    "$LZ5" -q -m
mkdir mm; mv m1.lz5 m2.lz5 m3.lz5 mm/
"$LZ5" -q -f -d -m mm/m1.lz5 mm/m2.lz5 mm/m3.lz5
check "-d -m decompresses each one"           sh -c 'cmp -s mm/m1 m1 && cmp -s mm/m2 m2 && cmp -s mm/m3 m3'
rm -f m1.lz5 m2.lz5 m3.lz5
"$LZ5" -q -f --multiple m1 m2
check "--multiple is -m"                      sh -c 'test -f m1.lz5 && test -f m2.lz5'

# --- -B1 ... -B7: block size in the frame descriptor (BD byte) ---
yes "block size test" | head -c 70000000 > big
for b in 1 2 3 4 5 6 7; do
    "$LZ5" -q -f -B$b big b.lz5
    check "-B$b writes block size id $b"       test "$(byte b.lz5 5)" = "${b}0"
    "$LZ5" -q -f -d b.lz5 b.out
    check "-B$b round trip"                    same b.out big
done
rm -f big b.out
"$LZ5" -q -f -BX text bx.lz5 && "$LZ5" -q -f -d bx.lz5 bx.out
check "-BX (block checksum) round trip"        same bx.out text
"$LZ5" -q -f -B9 text b9.lz5 && "$LZ5" -q -f -d b9.lz5 b9.out
check "-B9 (not a block size) still works" same b9.out text

# --- frame flags: --frame-crc --no-frame-crc --content-size --no-content-size ---
# FLG byte (offset 4): bit 3 = content size, bit 2 = content checksum
flg() { echo $(( 0x$(byte "$1" 4) )); }
"$LZ5" -q -f text f.lz5
check "the checksum is on by default"           test $(( $(flg f.lz5) & 4 )) -ne 0
check "the content size is off by default"      test $(( $(flg f.lz5) & 8 )) -eq 0
"$LZ5" -q -f --no-frame-crc text f.lz5
check "--no-frame-crc clears the flag"          test $(( $(flg f.lz5) & 4 )) -eq 0
"$LZ5" -q -f -d f.lz5 f.out; check "--no-frame-crc round trip" same f.out text
"$LZ5" -q -f --no-frame-crc --frame-crc text f.lz5
check "--frame-crc sets it again"               test $(( $(flg f.lz5) & 4 )) -ne 0
"$LZ5" -q -f --content-size text f.lz5
check "--content-size sets the flag"            test $(( $(flg f.lz5) & 8 )) -ne 0
"$LZ5" -q -f -d f.lz5 f.out; check "--content-size round trip" same f.out text
"$LZ5" -q -c --content-size < text > fs.lz5
check "--content-size from stdin (size unknown) still decodes" sh -c '"$0" -d -c fs.lz5 | cmp -s - text' "$LZ5"
"$LZ5" -q -f --content-size --no-content-size text f.lz5
check "--no-content-size clears it again"       test $(( $(flg f.lz5) & 8 )) -eq 0
# a damaged byte in a stored (incompressible) block: only the checksum sees it
"$LZ5" -q -f rand r.lz5
"$LZ5" -q -f --no-frame-crc rand rn.lz5
flip() { local v=$(( 0x$(byte "$1" 100) ^ 1 )); { head -c 100 "$1"; printf "\\$(printf %o $v)"; tail -c +102 "$1"; } > "$2"; }
flip r.lz5 rbad.lz5; flip rn.lz5 rnbad.lz5
refuse "the checksum catches a damaged byte"    "$LZ5" -q -t rbad.lz5
check "without it, the same damage goes unseen" "$LZ5" -q -t rnbad.lz5

# --- --sparse --no-sparse: same bytes either way; holes only where they can be ---
"$LZ5" -q -f holes h.lz5
"$LZ5" -q -f -d --sparse h.lz5 hs.out
"$LZ5" -q -f -d --no-sparse h.lz5 hn.out
check "--sparse output is correct"      same hs.out holes
check "--no-sparse output is correct"   same hn.out holes
"$LZ5" -q -d -c --sparse h.lz5 > hc.out
check "--sparse to stdout is correct"   same hc.out holes
if [ "$(uname -s)" = Linux ]; then
    blk() { du -k "$1" | cut -f1; }
    check "--sparse leaves holes"            test "$(blk hs.out)" -lt 1000
    check "--no-sparse writes every block"   test "$(blk hn.out)" -ge 2000
fi

# --- several frames in one file, and skippable frames ---
"$LZ5" -q -c text > cat.lz5; "$LZ5" -q -c rand >> cat.lz5
cat text rand > cat.ref
check "concatenated frames decode in order"   sh -c '"$0" -d -c cat.lz5 | cmp -s - cat.ref' "$LZ5"
{ printf '\120\052\115\030\004\000\000\000abcd'; cat t.lz5; } > skip.lz5
check "a skippable frame is skipped"          sh -c '"$0" -d -c skip.lz5 | cmp -s - text' "$LZ5"
check "... also when read from a pipe"         sh -c 'cat skip.lz5 | "$0" -d -c | cmp -s - text' "$LZ5"
{ cat t.lz5; printf '\120\052\115\030\004\000\000\000abcd'; cat t.lz5; } > skip2.lz5
cat text text > skip2.ref
check "... and between two frames from a pipe" sh -c 'cat skip2.lz5 | "$0" -d -c | cmp -s - skip2.ref' "$LZ5"
printf '\120\052\115\030\010\000\000\000abc' > skipcut.lz5
refuse "a cut skippable frame from a pipe is an error" sh -c 'cat skipcut.lz5 | "$0" -q -d -c > /dev/null' "$LZ5"

# --- short options can be grouped ---
echo old > g.lz5
"$LZ5" -9fq text g.lz5
"$LZ5" -q -f -9 text g9.lz5
check "-9fq is -9 -f -q"           same g.lz5 g9.lz5
"$LZ5" -dc g.lz5 > g.out
check "-dc is -d -c"               same g.out text
check "-tq is -t -q"               "$LZ5" -tq g.lz5

# --- -b -i#: benchmark mode ---
check "-b benchmarks a file"       sh -c '"$0" -b -i1 text 2>&1 | grep -q "text"' "$LZ5"
refuse "-b without a file name is an error"  "$LZ5" -q -b -i1
check "-b takes several files"     sh -c '"$0" -b -i1 text rand 2>&1 | grep -q "rand"' "$LZ5"
check "-b -9 benchmarks level 9"   sh -c '"$0" -b9 -i1 text >/dev/null 2>&1' "$LZ5"
check "-p (pause) waits for a key"  sh -c 'echo | "$0" -p -b -i1 text >/dev/null 2>&1' "$LZ5"

# --- c-ex common commands: a x t list info bench selftest ---
"$LZ5" -q -f a text cmd.lz5
check "a compresses"                          same cmd.lz5 c0.lz5
"$LZ5" -q -f x cmd.lz5 cmd.out
check "x decompresses"                        same cmd.out text
check "t verifies"                            "$LZ5" -q t cmd.lz5
check "a --help"                              sh -c '"$0" a --help 2>&1 | grep -q "Usage"' "$LZ5"
refuse "a with three names is a usage error"  "$LZ5" a text cmd.lz5 extra
check "list prints a frame"                   sh -c '"$0" -q list cmd.lz5 | grep -q "frame 1"' "$LZ5"
check "list --json"                           sh -c '"$0" -q --json list cmd.lz5 | grep -q "\"frame\":1"' "$LZ5"
check "info describes the frame"              sh -c '"$0" -q info cmd.lz5 | grep -q "LZ5 frame"' "$LZ5"
check "info on a foreign file exits 0"        "$LZ5" -q info text
check "info --json on a foreign file"         sh -c '"$0" -q --json info text | grep -q "\"lz5\":false"' "$LZ5"
check "selftest"                              "$LZ5" -q selftest
refuse "selftest takes no files"              "$LZ5" -q selftest text
check "a file named a is reachable as ./a"    sh -c 'cp text a && "$0" -q -f ./a a.cmd.lz5 && test -f a.cmd.lz5' "$LZ5"
refuse "--verify with stdin input is refused" sh -c '"$0" -q --verify a - < text > /dev/null' "$LZ5"
"$LZ5" -q --verify a text vf.lz5
check "--verify file round trip"              sh -c '"$0" -q -d -c vf.lz5 | cmp -s - text' "$LZ5"
"$LZ5" -q --verify a text > vout.lz5
check "--verify to stdout"                    sh -c '"$0" -q -d -c vout.lz5 | cmp -s - text' "$LZ5"
refuse "--verify-max too small"               sh -c '"$0" -q --verify-max=1 --verify a text > /dev/null 2>/dev/null' "$LZ5"
"$LZ5" -q a -o exact2.lz5 text
check "-o sets the output"                    test -f exact2.lz5
mkdir -p od && "$LZ5" -q a text --output-dir od
check "--output-dir places the output"        test -f od/text.lz5
"$LZ5" -q -n a text dry.lz5
check "-n writes nothing"                     sh -c '! test -e dry.lz5'
refuse "--max-output stops decoding"          "$LZ5" -q --max-output=10 x cmd.lz5 mo.out
check "... and writes no output"              sh -c '! test -e mo.out'
refuse "--max-memory refuses a bigger block"  "$LZ5" -q --max-memory=16K x cmd.lz5 mm.out
check "--no-sync round trip"                  sh -c '"$0" -q --no-sync -f a text ns.lz5 && "$0" -q -d -c ns.lz5 | cmp -s - text' "$LZ5"
check "--clean-temps runs"                    "$LZ5" -q --clean-temps
check "--help exits 0"                        sh -c '"$0" --help >/dev/null 2>&1' "$LZ5"
refuse "a directory input is refused"         sh -c '"$0" -q . >/dev/null 2>&1' "$LZ5"
check "empty stdin is a valid empty frame"    sh -c '"$0" </dev/null | "$0" -d | wc -c | tr -d " " | grep -qx 0' "$LZ5"
refuse "a -m with -o is a usage error"        "$LZ5" a -m -o nope text rand
head -c 6 cmd.lz5 > broken.lz5
rm -f cmd
refuse "several files continue after a failure" "$LZ5" -m -f x broken.lz5 cmd.lz5
check "... and the good file was decoded"       same cmd text

# --- terminal checks: console guard and automatic names (needs util-linux script) ---
if script -qec true /dev/null >/dev/null 2>&1; then
    tty() { script -qec "$*" /dev/null > tty.log 2>&1; }
    tty "'$LZ5' text"
    check "on a console, the output is named .lz5"     same text.lz5 c0.lz5
    mv text.lz5 auto.lz5; mkdir tt; mv auto.lz5 tt/
    (cd tt && script -qec "'$LZ5' auto.lz5" /dev/null >/dev/null 2>&1)
    check "on a console, .lz5 is removed on decompression" same tt/auto text
    rm -f x; cp text x
    tty "'$LZ5' -d ./x"   # ./x: a file, not the x command
    check "a name without .lz5 cannot be decompressed to a console" grep -q "Cannot determine an output filename" tty.log
    tty "'$LZ5' -c text > /dev/null; '$LZ5' text - ; echo rc=\$?"
    check "lz5 refuses to write binary to the console without -c" grep -q "refusing to write to console" tty.log
    tty "'$LZ5' < /dev/tty; echo rc=\$?"
    check "lz5 refuses to read from the console"   grep -q "refusing to read from a console" tty.log
    echo old > q.lz5
    printf 'n\n' | script -qec "'$LZ5' text q.lz5" /dev/null >/dev/null 2>&1
    check "answering n on a terminal keeps the file" sh -c 'test "$(cat q.lz5)" = old'
    printf 'y\n' | script -qec "'$LZ5' text q.lz5" /dev/null >/dev/null 2>&1
    check "answering y on a terminal overwrites it" same q.lz5 c0.lz5
fi

# --- 1.5.7 regressions ---
case "$(uname -s 2>/dev/null)" in *MINGW*|*MSYS*|*CYGWIN*|*Windows*) iswin=1 ;; *) iswin=0 ;; esac

# `t` verifies and never writes: it takes no output option, and -m tests any name
refuse "t rejects -o"                          "$LZ5" t -o out.bin c0.lz5 </dev/null
check  "t -o wrote nothing"                    sh -c '! [ -e out.bin ]'
refuse "t rejects --output-dir"                "$LZ5" t --output-dir=dir c0.lz5 </dev/null
check  "t --output-dir created nothing"        sh -c '! [ -e dir ]'
mkdir -p mdir; cp c0.lz5 mdir/a.lz5; cp c0.lz5 mdir/b.lz5; cp c0.lz5 mdir/noext
check  "t -m verifies files with any name"     sh -c '"$0" -q t -m mdir/a.lz5 mdir/b.lz5 mdir/noext </dev/null' "$LZ5"
check  "t -m wrote nothing"                    sh -c '[ "$(ls mdir | wc -l)" -eq 3 ]'

# the value of an option is never a command: `-o t` writes the file t
"$LZ5" -q -f -o t text >/dev/null 2>&1 </dev/null
check "-o t compresses into the file t"        same t c0.lz5
check "-o t keeps the input"                   sh -c '[ "$(wc -c < text)" -eq 1500000 ]'
"$LZ5" -q -f -o=eq.bin text >/dev/null 2>&1 </dev/null
check "-o=FILE"                                same eq.bin c0.lz5

# limits apply to every frame: also from stdin, after another frame, after a skippable one
"$LZ5" -q -f -B2 rand b2.lz5
"$LZ5" -q -f empty e.lz5
cat e.lz5 b2.lz5 > two.lz5
{ printf '\x50\x2a\x4d\x18\x04\x00\x00\x00abcd'; cat b2.lz5; } > skip.lz5
refuse "--max-memory on the second frame"      sh -c '"$0" -q t --max-memory=128K two.lz5 </dev/null' "$LZ5"
refuse "--max-memory after a skippable frame"  sh -c '"$0" -q t --max-memory=128K skip.lz5 </dev/null' "$LZ5"
refuse "--max-memory from stdin"               sh -c '"$0" -q -d --max-memory=128K -c < b2.lz5 > /dev/null' "$LZ5"
check  "--max-memory large enough passes"      sh -c '"$0" -q t --max-memory=256K two.lz5 </dev/null' "$LZ5"
refuse "--max-output counts every frame"       sh -c '"$0" -q t --max-output=200000 two.lz5 </dev/null' "$LZ5"
check  "--max-output large enough passes"      sh -c '"$0" -q t --max-output=400000 two.lz5 </dev/null' "$LZ5"
refuse "an overflowing --max-output"           sh -c '"$0" -q t --max-output=99999999999999999999999 e.lz5 </dev/null' "$LZ5"
refuse "--max-output 2^64"                     sh -c '"$0" -q t --max-output=18446744073709551616 e.lz5 </dev/null' "$LZ5"
refuse "--output-dir= (empty)"                 sh -c '"$0" -q --output-dir= text out </dev/null' "$LZ5"
# --max-output counts every frame together, and nothing beyond the limit reaches stdout
cat b2.lz5 b2.lz5 > twice.lz5
"$LZ5" -q -d --max-output=400000 -c twice.lz5 > over.out 2>/dev/null; rc=$?
check "--max-output over two frames fails"     sh -c "[ $rc -ne 0 ]"
check "and stdout got at most the limit"       sh -c "[ $(wc -c < over.out) -le 400000 ]"
# a value that ends in o is still a value: -o=video does not swallow the command
mkdir -p oo; cp c0.lz5 oo/a.lz5
check "-o=FILE ending in o keeps the command"  sh -c 'cd oo && "$0" -q x -o=video a.lz5 </dev/null && cmp -s video ../text' "$LZ5"

# skippable frames: a long run is a loop, and a truncated area is an error
printf '\x50\x2a\x4d\x18\xe8\x03\x00\x00xxxxxxxxxx' > trunc.lz5
refuse "a truncated skippable area is an error" sh -c '"$0" -q t trunc.lz5 </dev/null' "$LZ5"
printf '\x50\x2a\x4d\x18\x00\x00\x00\x00' > one.skip
i=0; while [ $i -lt 7 ]; do cat one.skip one.skip one.skip one.skip one.skip one.skip one.skip one.skip > ten.skip; mv ten.skip one.skip; i=$((i+1)); done
check "two million skippable frames do not overflow the stack" sh -c '"$0" -q t one.skip </dev/null' "$LZ5"
rm -f one.skip

# the decoder rejects these; list must not call them valid
printf '\x05\x22\x4d\x18\x60\x10\x8e\x0a\x00\x00\x00\x07\x00\x00\x05\x28\x68\x65\x6c\x6c\x6f\x00\x00\x00\x00' > off0.lz5
refuse "a block with offset 0 is rejected"     sh -c '"$0" -q t off0.lz5 </dev/null' "$LZ5"
cp c0.lz5 ver2.lz5; printf '\xa4' | dd of=ver2.lz5 bs=1 seek=4 conv=notrunc 2>/dev/null
refuse "a frame with version 2 is rejected"    sh -c '"$0" -q t ver2.lz5 </dev/null' "$LZ5"
refuse "list rejects it too"                   sh -c '"$0" -q list ver2.lz5 </dev/null' "$LZ5"
check "list still accepts a good frame"        sh -c '"$0" -q list c0.lz5 </dev/null' "$LZ5"
# a frame with block checksums is not supported: list and info must say so, like the decoder
cp c0.lz5 bc.lz5; printf '\x74' | dd of=bc.lz5 bs=1 seek=4 conv=notrunc 2>/dev/null
refuse "t rejects a frame with block checksums" sh -c '"$0" -q t bc.lz5 </dev/null' "$LZ5"
refuse "list rejects it too"                    sh -c '"$0" -q list bc.lz5 </dev/null' "$LZ5"
refuse "info rejects it too"                    sh -c '"$0" -q info bc.lz5 </dev/null' "$LZ5"
# a read error is not a clean end (a directory, for one), and -n cannot turn a test into a no-op
mkdir -p adir
refuse "list on a directory is an error"        sh -c '"$0" -q list adir </dev/null' "$LZ5"
refuse "info on a directory is an error"        sh -c '"$0" -q info adir </dev/null' "$LZ5"
refuse "t -n on a broken file fails"            sh -c '"$0" -q t -n broken.lz5 </dev/null' "$LZ5"
check  "t -n on a good file passes"             sh -c '"$0" -q t -n c0.lz5 </dev/null' "$LZ5"
# a long destination name still gets its temporary next to it (both forms of the name)
if [ $iswin -eq 0 ]; then
    long245=$(printf 'l%.0s' $(seq 1 245)); long225=$(printf 'l%.0s' $(seq 1 225))
    check "a 245-byte destination name works"    sh -c '"$0" -q -f text "$1" </dev/null && "$0" -q -dc "$1" | cmp -s - text' "$LZ5" "$long245"
    check "a 225-byte destination name works"    sh -c '"$0" -q -f text "$1" </dev/null && "$0" -q -dc "$1" | cmp -s - text' "$LZ5" "$long225"
fi

# -m: a failure does not stop the rest, the exit code says so, and every file is checked
cp c0.lz5 g1.lz5; cp c0.lz5 g2.lz5; head -c 20 c0.lz5 > broken.lz5
refuse "-m returns 1 when a file fails"        sh -c '"$0" -q -d -m -f g1.lz5 broken.lz5 g2.lz5 </dev/null' "$LZ5"
check  "-m decoded the first and the last"     sh -c 'cmp -s g1 text && cmp -s g2 text'
check  "-m left no output for the broken one"  sh -c '! [ -e broken ]'
printf 'not lz5' > notlz5.lz5; cp c0.lz5 h1.lz5
refuse "-m: a second file that is not LZ5"     sh -c '"$0" -q -d -m h1.lz5 notlz5.lz5 </dev/null' "$LZ5"
check  "-m: no empty output for it"            sh -c '! [ -e notlz5 ]'
if ( ulimit -n 40 ) 2>/dev/null; then
    mkdir -p many; for i in $(seq 1 200); do cp e.lz5 "many/f$i.lz5"; done
    ( ulimit -n 40; "$LZ5" -q -d -m -f many/*.lz5 >/dev/null 2>&1 </dev/null )
    check "-m with 200 files under ulimit -n 40 (no descriptor leak)" sh -c '[ -f many/f200 ]'
fi

# `--` ends the options: a file called `t` is a file, not the t command
mkdir -p dd; cp c0.lz5 dd/t
refuse "t with -c is refused"                  sh -c 'cd dd && "$0" -q -dc t </dev/null >/dev/null 2>&1' "$LZ5"
check  "t with -c wrote nothing"               sh -c '! [ -e dd/out.bin ]'
refuse "t --stdout is refused"                 sh -c '"$0" -q t --stdout c0.lz5 </dev/null >/dev/null 2>&1' "$LZ5"
check "with --, it is the file t"                            sh -c 'cd dd && "$0" -q -dc -- t </dev/null | cmp -s - ../text' "$LZ5"
check  "--version names the compiler and the system"         sh -c '"$0" --version 2>&1 | grep -q "Compiler:"' "$LZ5"

# --json is valid UTF-8 whatever the file name (bytes that are not UTF-8 become \ufffd).
# Only where such a name can exist: APFS (macOS) refuses it, and so does Windows.
if [ $iswin -eq 0 ] && ( : > "$(printf 'n\xf5probe')" ) 2>/dev/null; then
    cp c0.lz5 "$(printf 'n\xf5m.lz5')";             "$LZ5" -q list --json "$(printf 'n\xf5m.lz5')"             > j1.out 2>/dev/null
    cp c0.lz5 "$(printf 'n\xe0\x80\x80m.lz5')";     "$LZ5" -q list --json "$(printf 'n\xe0\x80\x80m.lz5')"     > j2.out 2>/dev/null
    cp c0.lz5 "$(printf 'n\xed\xa0\x80m.lz5')";     "$LZ5" -q list --json "$(printf 'n\xed\xa0\x80m.lz5')"     > j3.out 2>/dev/null
    cp c0.lz5 "$(printf 'n\xf4\x90\x80\x80m.lz5')"; "$LZ5" -q list --json "$(printf 'n\xf4\x90\x80\x80m.lz5')" > j4.out 2>/dev/null
    check "--json is valid UTF-8 for any file name" sh -c 'for f in j1.out j2.out j3.out j4.out; do iconv -f UTF-8 -t UTF-8 "$f" >/dev/null 2>&1 || exit 1; grep -q "ufffd" "$f" || exit 1; done'
fi
# a finished single-block file reports 100%, whatever its size (1500001 is not a multiple of 100)
head -c 1500001 /dev/urandom > pbig
"$LZ5" -15 -f -o pbig.lz5 pbig --progress=always 2> pbig.err >/dev/null </dev/null
check "a finished single-block file shows 100%"  sh -c 'grep "^compress " pbig.err | grep -q "(100%)"'

# notices, progress and colour on a redirected stderr
"$LZ5" -c text 2> n1.err >/dev/null </dev/null
"$LZ5" -q -c text 2> n2.err >/dev/null </dev/null
check "the verification notice is shown"       grep -q "verification skipped" n1.err
check "-q silences it"                         sh -c '! grep -q "verification skipped" n2.err'
"$LZ5" -v -f text pv.out 2> pv.err >/dev/null </dev/null
# (on Windows the CRT turns every "\n" into "\r\n", so only a CR inside a line counts)
check "no carriage returns when stderr is not a terminal" sh -c '! grep -q "$(printf "\r.")" pv.err'
check "'--verify-max 1M' (separate value)"     sh -c '"$0" -q --verify-max 1M --verify --stdout text > /dev/null </dev/null' "$LZ5"
check "'--progress never'"                     sh -c '"$0" -q --progress never -c text > /dev/null </dev/null' "$LZ5"
check "'--color never'"                        sh -c '"$0" -q --color never -c text > /dev/null </dev/null' "$LZ5"

if [ $iswin -eq 0 ] && command -v timeout >/dev/null 2>&1 && mkfifo fifo 2>/dev/null; then
    ( cat text > fifo ) & feeder=$!
    timeout 60 "$LZ5" -q -c fifo > fifo.lz5 2>/dev/null; rc=$?
    kill $feeder 2>/dev/null; wait $feeder 2>/dev/null
    check "a FIFO input does not hang with the default verification" sh -c "[ $rc -eq 0 ]"
    "$LZ5" -q -dc fifo.lz5 > fifo.out 2>/dev/null
    check "and is compressed correctly"         same fifo.out text
fi
if [ $iswin -eq 0 ] && ln -s target.bin link.lz5 2>/dev/null; then
    echo old > target.bin
    "$LZ5" -q -f text link.lz5 >/dev/null 2>&1 </dev/null
    check "a symlink destination stays a link"  sh -c '[ -L link.lz5 ]'
    check "and its target holds the frame"     sh -c '"$0" -q -dc target.bin | cmp -s - text' "$LZ5"
    ln -s new.bin dangling.lz5
    "$LZ5" -q text dangling.lz5 >/dev/null 2>&1 </dev/null
    check "a dangling symlink is written through" sh -c '[ -L dangling.lz5 ] && [ -f new.bin ]'
fi

check "no temporary output is left behind" sh -c '! ls ./*.lz5tmp.* 2>/dev/null'

echo
echo "checks: $((pass+fail))   failures: $fail"
[ $fail -eq 0 ] && echo "RESULT: every option works" || echo "RESULT: FAILURE"
[ $fail -eq 0 ]
