#!/bin/sh
# Runs every test in tests/ against ./zc. Usage: sh tests/run.sh   (or: make test)
cd "$(dirname "$0")/.." || exit 1
ZC=./dist/zc
pass=0; fail=0
ok()  { pass=$((pass+1)); }
bad() { fail=$((fail+1)); echo "FAIL: $1 ($2)"; }

# programs that must run and print exactly the .out file
for f in tests/ok/*.zrc; do
    exp="${f%.zrc}.out"
    if $ZC run "$f" 2>&1 | cmp -s - "$exp"; then ok; else bad "$f" "output differs"; fi
done

# programs that must fail to compile; first line is "-- error: <text the message contains>"
for f in tests/err/*.zrc; do
    want=$(head -1 "$f" | sed 's/^-- error: //')
    got=$($ZC check "$f" 2>&1); rc=$?
    if [ $rc -ne 0 ] && echo "$got" | grep -q -- "$want"; then ok; else bad "$f" "expected error containing: $want"; fi
done

# programs that must trap when run; first line is "-- trap: <text stderr contains>"
for f in tests/trap/*.zrc; do
    want=$(head -1 "$f" | sed 's/^-- trap: //')
    got=$($ZC run "$f" 2>&1); rc=$?
    if [ $rc -ne 0 ] && echo "$got" | grep -q -- "$want"; then ok; else bad "$f" "expected trap containing: $want"; fi
done

# release builds wrap on overflow instead of trapping, but division by zero still traps
tmp=$(mktemp -d)
$ZC build tests/trap/overflow.zrc -o "$tmp/ovf" && out=$("$tmp/ovf" 2>&1)
if [ "$out" = "-9223372036854775808" ]; then ok; else bad "build/overflow" "expected a wrapped value, got: $out"; fi
$ZC build tests/trap/divzero.zrc -o "$tmp/dz" --release && "$tmp/dz" >/dev/null 2>&1
if [ $? -ne 0 ]; then ok; else bad "build/divzero" "division by zero must trap in release too"; fi
rm -rf "$tmp"

# zarc: runs a file directly, caches the compiled program, understands a #! line
ZARC=./dist/zarc
cache=$(mktemp -d)
export ZARC_CACHE_DIR="$cache"
if [ "$($ZARC tests/ok/hello.zrc)" = "Hello from Zarc!" ]; then ok; else bad "zarc/run" "wrong output"; fi
if [ "$(ls "$cache" | wc -l)" -eq 1 ]; then ok; else bad "zarc/cache" "expected one cached program"; fi
if [ "$($ZARC tests/ok/hello.zrc)" = "Hello from Zarc!" ] && [ "$(ls "$cache" | wc -l)" -eq 1 ]; then ok; else bad "zarc/cache-hit" "second run differs or recompiled"; fi
script="$cache/script.zrc"
printf '#!/usr/bin/env zarc\nmain :: () { print("from a script") }\n' > "$script"
chmod +x "$script"
if [ "$(PATH="$PWD/dist:$PATH" "$script")" = "from a script" ]; then ok; else bad "zarc/shebang" "script did not run"; fi
if $ZARC tests/err/immutable.zrc >/dev/null 2>&1; then bad "zarc/error" "a bad program must fail"; else ok; fi
unset ZARC_CACHE_DIR
rm -rf "$cache"

echo "passed: $pass, failed: $fail"
[ "$fail" -eq 0 ]
