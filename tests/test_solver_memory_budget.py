"""Memory budget of the mate searches (doc/mate_usage.md「探索のメモリ予算」)."""

from __future__ import annotations

import sys

import pytest

import csplendor as cs
from scripts.mate_solver import load_game_from_usi_text
from tests.test_reveal_verified_solver import BENCH_POSITION

MiB = 1 << 20
GiB = 1 << 30
FALLBACK = 512_000_000
BYTES_PER_STATE = 256


def test_budget_is_a_quarter_of_the_injected_free_memory():
    assert cs.solver_memory_budget_bytes(available_bytes=4 * GiB) == GiB
    assert cs.solver_memory_budget_bytes(available_bytes=1 * GiB) == 256 * MiB


def test_budget_is_clamped():
    assert cs.solver_memory_budget_bytes(available_bytes=100 * MiB) == 64 * MiB
    assert cs.solver_memory_budget_bytes(available_bytes=100 * GiB) == 2 * GiB
    # Unknown free memory: the former fixed default (2,000,000 states).
    assert cs.solver_memory_budget_bytes(available_bytes=0) == FALLBACK
    assert cs.resolve_max_memo_states(memory_budget_bytes=FALLBACK) == 2_000_000


def test_explicit_cap_wins():
    assert cs.resolve_max_memo_states(12_345) == 12_345
    assert cs.resolve_max_memo_states(12_345, memory_budget_bytes=BYTES_PER_STATE) == 12_345


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="reads /proc/meminfo")
def test_free_memory_is_detected_on_linux():
    assert cs.available_memory_bytes() > 0
    detected = cs.resolve_max_memo_states()
    assert 64 * MiB // BYTES_PER_STATE <= detected <= 2 * GiB // BYTES_PER_STATE


@pytest.mark.parametrize("jobs", [1, 2])
def test_depth_sweep_passes_one_cap_to_every_depth(jobs):
    # The cap is resolved once per call in C++ (src/exact_mate_search.h) and
    # shared by every depth and thread: one table, never split by jobs.
    game = load_game_from_usi_text(BENCH_POSITION)
    options = dict(attacker=0, min_depth=1, max_depth=3, time_limit_seconds=60.0, jobs=jobs)
    capped = cs.search_reveal_verified_mate_depths(game, max_memo_states=50, **options)
    # The parallel depth 3 flushes its shared table at the cap too (only the
    # root's and level 1's decided entries are kept beyond it).
    assert capped["attempts"][-1]["jobs"] == jobs
    assert capped["attempts"][-1]["stats"]["memo_flushes"] > 0
    explicit = cs.search_reveal_verified_mate_depths(game, max_memo_states=5_000_000, **options)
    detected = cs.search_reveal_verified_mate_depths(game, **options)
    assert explicit["stats"]["memo_flushes"] == detected["stats"]["memo_flushes"] == 0
    for searched in (capped, explicit, detected):
        assert searched["status"] == "no_mate_within_max_depth"
        assert searched["verified_no_mate_through_depth"] == 3


def test_depth_sweep_resolves_the_budget_once_for_every_depth():
    # A budget of 50 states must reach every depth's search as the same cap.
    # A sweep that let each depth resolve its own cap (from the free memory)
    # would not flush and would visit fewer nodes.
    game = load_game_from_usi_text(BENCH_POSITION)

    def nodes(**fields):
        config = cs.ExactMateSearchConfig()
        config.attacker, config.min_depth, config.max_depth = 0, 1, 3
        for name, value in fields.items():
            setattr(config, name, value)
        result = cs.exact_mate_search(game, config)
        assert result.status == "no_mate_within_max_depth"
        return result.nodes

    budgeted = nodes(memory_budget_bytes=50 * BYTES_PER_STATE)
    assert budgeted == nodes(max_memo_states=50)
    assert budgeted > nodes(max_memo_states=5_000_000)
