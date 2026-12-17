"""Compare C byte for byte. Run from a v5.6 checkout with review/ copied in."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys

old, baseline, shared, fixed, dispatch = sys.argv[1:]
sample = Path("review/sample").read_text().splitlines()
probes = sorted(str(f) for f in Path("review/v56/probes").glob("*.rb") if f.name != "wide.rb")


def compare(f):
    def emit(compiler, flags):
        result = subprocess.run([compiler, *flags, "-S", f], capture_output=True, check=True)
        assert result.stdout.startswith(b"/* Generated"), f
        return result.stdout

    changes = []
    default = emit(baseline, [])
    if f in sample and default != emit(old, []).replace(
            str(Path(old).resolve().parents[1]).encode(), str(Path(baseline).resolve().parents[1]).encode()):
        changes.append("default v5.4 to v5.6")
    for mode, flags in (("default", []), ("LIR", ["--lir", "--check-lir-effects"])):
        ref = emit(baseline, flags) if flags else default
        if emit(shared, flags) != ref:
            changes.append(mode + " shared")
        if emit(fixed, flags) != ref:
            changes.append(mode + " core")
        if emit(dispatch, flags) != ref:
            changes.append(mode + " full prototype")
    return changes


with ThreadPoolExecutor(4) as pool:
    totals = Counter()
    for f, changes in zip(sample + probes, pool.map(compare, sample + probes)):
        for change in changes:
            print(f, change)
            totals[change] += 1
print(len(sample), "sample files and", len(probes), "probes")
print(dict(totals))
