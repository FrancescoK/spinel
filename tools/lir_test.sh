#!/bin/sh
# The programs of test/lir, compiled with --lir: each prints what CRuby does
# (its .expected) in both overflow modes and with a collection at nearly
# every allocation, and the methods its .steps names, no others, are the ones
# written through typed steps, each a decision of its own (src/decide.c) that a
# list without it takes back. UPDATE=1 writes the .steps anew.
cd "$(dirname "$0")/.." || exit 1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/spinel-lir.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
bad=0 n=0
fail() { echo "lir-test: FAIL $1"; bad=1; }
for rb in test/lir/*.rb; do
  base=${rb%.rb} n=$((n + 1))
  bin/spinel --dump-lir -c "$rb" -o "$tmp/p.c" > "$tmp/dump" 2>&1 || { fail "$rb: no C"; continue; }
  sed -n 's/^\([^ :][^ :]*\): [a-z].*$/\1/p' "$tmp/dump" > "$tmp/all"
  sed -n 's/^\([^ :][^ :]*\): refused: .*$/\1/p' "$tmp/dump" > "$tmp/refused"
  grep -vxF -f "$tmp/refused" "$tmp/all" | sort > "$tmp/steps"
  [ -n "$UPDATE" ] && cp "$tmp/steps" "$base.steps"
  diff "$base.steps" "$tmp/steps" || fail "$rb: other methods go through steps"
  bin/spinel --lir --decisions-log="$tmp/log.keys" -c "$rb" -o "$tmp/p.c" > "$tmp/log" 2>&1 || fail "$rb: no C with a log"
  sed -n 's/^typed-steps@#//p' "$tmp/log.keys" | sort | diff "$base.steps" - || fail "$rb: the log names other methods"
  : > "$tmp/none"
  bin/spinel --dump-lir --decisions="$tmp/none" "$rb" -o "$tmp/p" > "$tmp/dump" 2>&1 && "$tmp/p" 2>&1 | diff "$rb.expected" - || fail "$rb, every decision denied"
  [ "$(grep -c ': refused: ' "$tmp/dump")" = "$(wc -l < "$tmp/all" | tr -d ' ')" ] || fail "$rb: a denied method went through steps"
  for mode in raise wrap; do
    bin/spinel --lir --int-overflow=$mode "$rb" -o "$tmp/p" > "$tmp/log" 2>&1 || { cat "$tmp/log"; fail "$rb $mode: does not build"; continue; }
    "$tmp/p" 2>&1 | diff "$rb.expected" - || fail "$rb $mode"
    SPINEL_GC_OBJ_BUDGET=1 SPINEL_GC_HEADROOM_KB=1 "$tmp/p" 2>&1 | diff "$rb.expected" - || fail "$rb $mode, collecting often"
  done
done
[ $bad = 0 ] && echo "lir-test: pass ($n programs)"
exit $bad
