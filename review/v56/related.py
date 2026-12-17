"""Run the extra dispatch tests with and without LIR. Execute in a built checkout."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import tempfile

compiler = os.getenv("SPINEL", "bin/spinel")
files = Path("review/v56/related").read_text().splitlines()


def run(path):
    expected = Path(path + ".expected").read_bytes()
    row = [path]
    with tempfile.TemporaryDirectory() as d:
        exe = str(Path(d) / "probe")
        for flags in ([], ["--lir", "--check-lir-effects"]):
            result = subprocess.run([compiler, *flags, path, "-o", exe], capture_output=True)
            if result.returncode:
                row.extend(["build-error"] * 2)
                continue
            for env in ({}, {"SPINEL_GC_STRESS": "2", "SPINEL_GC_VERIFY": "1"}):
                result = subprocess.run([exe], capture_output=True, env={**os.environ, **env}, timeout=30)
                row.append("pass" if result.returncode == 0 and result.stdout == expected else "FAIL")
    return row


print("file\tdefault\tstress\tlir\tlir_stress")
with ThreadPoolExecutor(4) as pool:
    for row in pool.map(run, files):
        print("\t".join(row), flush=True)
