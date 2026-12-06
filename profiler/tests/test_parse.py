#!/usr/bin/env python3
"""Smoke test for analysis/parse_trace.py using synthetic JM/CSF traces."""

import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PARSER = ROOT / "analysis" / "parse_trace.py"


def run(fixture: str, csf: bool = False) -> str:
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "out.csv"
        cmd = [sys.executable, str(PARSER), str(ROOT / "tests" / "fixtures" / fixture),
               "-o", str(out)]
        if csf:
            cmd.append("--csf")
        subprocess.run(cmd, check=True)
        return out.read_text()


def main() -> int:
    jm = run("jm_small.trace")
    assert "GPU_CONTROL" in jm, jm
    assert "JOB_CONTROL" in jm, jm
    assert "MMU" in jm, jm

    csf = run("csf_small.trace", csf=True)
    assert "GPU_CONTROL" in csf, csf
    assert "JOB_CONTROL" in csf, csf
    assert "MMU_CONTROL" in csf, csf
    assert "DOORBELL" in csf, csf

    print("parse_trace smoke test passed (JM + CSF)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
