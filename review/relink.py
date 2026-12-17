"""Link a variant of bin/spinel using sources or review patches and a local clean-build log."""
import subprocess as sp
from pathlib import Path
import shlex,sys
exe,*units=sys.argv[1:]
lines=Path("build/review/build.log").read_text().splitlines()
link=next(l for l in reversed(lines) if l.endswith(" -o bin/spinel"))
for name in units:
    f,_,patch=name.partition(':')
    src='src/'+f+'.c'
    target="build/review/"+exe+"-"+f
    cc=next(l for l in reversed(lines) if ' -c '+src+' ' in l)
    if patch:
        sp.run(['patch','-o',target+'.c',src,patch],check=True)
        cc=cc.replace(src,target+'.c')
    cc=cc.replace("build/csrc/"+f+".",target+".")
    link=link.replace("build/csrc/"+f+".o",target+".o")
    sp.run(shlex.split(cc),check=True)
sp.run(shlex.split(link.replace(' -o bin/spinel',' -o bin/'+exe)),check=True)
