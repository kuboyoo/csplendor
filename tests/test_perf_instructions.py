"""The instruction-count comparison of the perf-instructions CI job (doc/performance_ci.md §2)."""

import os
import stat
import subprocess
import sys
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "perf_instructions.py"

# A stand-in for valgrind: the count depends on the tree (PYTHONPATH), the command and the workload.
FAKE_VALGRIND = """#!/bin/sh
for last; do :; done
command=$(eval echo \\${$(($# - 1))})
case "$PYTHONPATH:$command:$last" in
  *head:run:mate) echo "==1== I   refs:      1,100,000" >&2 ;;
  *head:run:rules) exit 1 ;;
  *:run:*) echo "==1== I   refs:      1,000,000" >&2 ;;
  *:prepare:*) echo "==1== I   refs:      100,000" >&2 ;;
esac
"""


@pytest.mark.skipif(sys.platform.startswith("win"), reason="POSIX shell stand-in for valgrind")
def test_compare_subtracts_prepare_and_warns_above_threshold(tmp_path):
    valgrind = tmp_path / "valgrind"
    valgrind.write_text(FAKE_VALGRIND)
    valgrind.chmod(valgrind.stat().st_mode | stat.S_IEXEC)
    for tree in ("base", "head"):
        (tmp_path / tree).mkdir()
    summary = tmp_path / "summary.md"
    env = dict(os.environ, GITHUB_STEP_SUMMARY=str(summary))
    result = subprocess.run(
        [sys.executable, str(SCRIPT), "compare", "--base", str(tmp_path / "base"),
         "--head", str(tmp_path / "head"), "--threshold", "3", "--valgrind", str(valgrind)],
        capture_output=True, text=True, check=True, env=env)
    # mate: (1,100,000 - 100,000) / (1,000,000 - 100,000) = 1.111
    assert "| mate | 900,000 | 1,000,000 | 1.111 |" in result.stdout
    assert "| v3_site | 900,000 | 900,000 | 1.000 |" in result.stdout
    assert "| rules | 900,000 | — | 比べられない |" in result.stdout
    warnings = [line for line in result.stdout.splitlines() if line.startswith("::warning")]
    assert len(warnings) == 1 and "mate +11.1%" in warnings[0]
    assert "| mate | 900,000 | 1,000,000 | 1.111 |" in summary.read_text(encoding="utf-8")
