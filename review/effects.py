"""Negative test of the NO_GC checker. Creates ONLY an isolated compiler for --check-lir-verify."""
from pathlib import Path
import subprocess as sp
import shlex
import sys
log = Path(sys.argv[1] if len(sys.argv)>1 else 'build/review/build.log')
lines = log.read_text().splitlines()
cc = next(line for line in lines if " -c src/builtin_ops.c " in line)
link = next(line for line in lines if line.endswith(" -o bin/spinel"))
s = Path("src/builtin_ops.c").read_text()
# Model a byte-returning symbol row. sp_sym_to_s is allowed. The implicit
# byte -> handle wrapper can allocate, but doesn't appear in the raw text.
row = next(line for line in s.splitlines() if '{ TY_SYMBOL, "id2name",' in line and "BP_ZERO_TEMPLATE" in line)
new = row.replace("sp_sym_to_s_new($r)", "sp_sym_to_s($r)").replace("BOPF_RET_HANDLE", "0").replace("BP_ZERO_TEMPLATE }","BP_ZERO_TEMPLATE, .eff_flags = BOP_EFF_NO_GC }")
assert "BOP_EFF_NO_GC" in new and "BOPF_RET_HANDLE" not in new and "sp_sym_to_s($r)" in new
Path('build/review/effects.c').write_text(s.replace(row,new))
cc = cc.replace('src/builtin_ops.c','build/review/effects.c').replace('build/csrc/builtin_ops.','build/review/effects.')
link = link.replace('build/csrc/builtin_ops.o','build/review/effects.o').replace(' -o bin/spinel',' -o bin/spinel-check-mutation')
sp.run(shlex.split(cc),check=True)
sp.run(shlex.split(link),check=True)
print(new,flush=True)
prog = 'bin/spinel-check-mutation'
check=sp.run([prog,'--check-lir-verify','review/probes/aliases.rb'])
print('checker status',check.returncode,flush=True)
assert check.returncode == 1
