#!/bin/sh
set -eu
mkdir -p build/review
for n in "${@:-8000}"; do
  for shape in flat guarded; do
    f=build/review/$shape-$n
    ruby review/scale.rb "$n" str >"$f.rb"
    if test "$shape" = flat; then
      sed 's/ if x > 0$//' "$f.rb" >"$f.tmp"
      mv "$f.tmp" "$f.rb"
    fi
    for bin in spinel; do
      bin/$bin --lir --lir-trace -S "$f.rb" >"$f-$bin.c" 2>"$f-$bin.trace"
      grep -q 'method test .*backend=lir' "$f-$bin.trace"
      printf '%s %s %s ' "$bin" "$shape" "$n"
      awk '/^static .*sp_test\(.* \{$/{p=1} p && /_gcf.p\[/{n++} p && /^}/{p=0} END{print n+0}' "$f-$bin.c"
    done
  done
done
