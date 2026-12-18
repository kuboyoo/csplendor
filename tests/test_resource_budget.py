"""Peak memory ceilings of fixed engine workloads (doc/performance_ci.md §1).

Each workload runs in its own process; the growth of the peak RSS over the RSS before the workload must stay
under its ceiling. Raising a ceiling needs the reason (what grew and by how much) in the commit.
"""

import subprocess
import sys
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "perf_instructions.py"

# KiB; about 1.35-1.5x the growth measured at 881a07a (2026-12-18).
CEILINGS_KIB = {
    "v3_dlsplendor": 60 * 1024,  # measured 43-45 MiB
    "v3_site": 5 * 1024,  # measured 3.2 MiB
    "mate": 14 * 1024,  # measured 9.7-10.1 MiB
}


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="reads /proc/self/status")
@pytest.mark.parametrize("workload", sorted(CEILINGS_KIB))
def test_peak_memory_stays_under_its_ceiling(workload):
    result = subprocess.run([sys.executable, str(SCRIPT), "rss", workload],
                            capture_output=True, text=True, check=True)
    growth = int(result.stdout.split()[-1])
    assert growth <= CEILINGS_KIB[workload], (
        f"{workload} peak RSS grew by {growth} KiB (ceiling {CEILINGS_KIB[workload]} KiB)")
