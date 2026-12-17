"""Run at the v5.6 repository root with v5.4, v5.5 and v5.6 compiler paths."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys

sample = Path("review/sample").read_text().splitlines()
ops = re.compile(r'\b(obj_cls_id|obj_cast|obj_field_get|obj_field_set|call_math|ptr_eq|ptr_ne|hash_has_key)\b')


def collect(path):
    counts = Counter()
    rows = []
    traces = []
    for compiler in sys.argv[1:4]:
        result = subprocess.run([compiler, "--lir", "--check-lir-effects", "--lir-trace", "-S", path],
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, check=True)
        trace = {}
        for entry, backend, reason in re.findall(r'^method .* entry=(\S+) backend=(\S+) reason=(\S+)', result.stderr, re.M):
            assert entry not in trace
            trace[entry] = "lir" if backend == "lir" else reason
        traces.append(trace)
    assert traces[0].keys() == traces[1].keys() == traces[2].keys()
    dump = subprocess.check_output([sys.argv[3], "--lir", "--dump-lir", path], text=True)
    bodies = re.split(r'^fn (\S+?)\(', dump, flags=re.M)
    emitted = dict(zip(bodies[1::2], bodies[2::2]))
    assert set(emitted) == {e for e, v in traces[2].items() if v == "lir"}, path
    for entry in traces[0]:
        states = [t[entry] for t in traces]
        selected = tuple(s == "lir" for s in states)
        counts[selected] += 1
        found = sorted(set(ops.findall(emitted.get(entry, ""))))
        for op in found:
            counts[op] += 1
        if len(set(selected)) > 1:
            rows.append([path, entry, *states, ",".join(found) or "-"])
    return counts, rows


assert len(sys.argv) == 4
totals = Counter()
print("file\tentry\tv54\tv55\tv56\tv56_ops")
with ThreadPoolExecutor(4) as pool:
    for counts, rows in pool.map(collect, sample):
        totals.update(counts)
        for row in rows:
            print("\t".join(row))
print(totals, file=sys.stderr)
