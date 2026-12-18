#!/usr/bin/env python3
"""Repeatable R6 benchmark for the native solvers."""

from __future__ import annotations

import argparse
import json
import os
import resource
import statistics
import sys
import time
from pathlib import Path
from typing import Callable, Dict, List, Tuple

REPO_ROOT = Path(
    os.environ.get(
        "CSPLENDOR_BENCH_REPO_ROOT",
        Path(__file__).resolve().parents[1],
    )
).resolve()
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

import csplendor as cs  # noqa: E402


def _visible_fixture() -> cs.Game:
    game = cs.Game(seed=0)
    game.board.visible = [
        [7, -1, -1, -1],
        [-1, -1, -1, -1],
        [-1, -1, -1, -1],
    ]
    game.board.decks = [[15], [], []]
    game.board.bank = [0, 0, 0, 0, 0, 0]
    player = game.board.get_player(0)
    player.points = 14
    player.bonuses = [10, 10, 10, 10, 10]
    game.board.set_player(0, player)
    return game


def _reveal_fixture() -> cs.Game:
    game = cs.Game(seed=0)
    game.board.current_player = 1
    player = game.board.get_player(1)
    player.points = 14
    player.bonuses = [10, 10, 10, 10, 10]
    game.board.set_player(1, player)
    return game


def _sample(
    operation: Callable[[], int],
    *,
    calls: int,
    repetitions: int,
) -> Dict[str, object]:
    operation()
    samples: List[Dict[str, float]] = []
    for _ in range(repetitions):
        nodes = 0
        started = time.perf_counter()
        for _ in range(calls):
            nodes += operation()
        elapsed = time.perf_counter() - started
        samples.append(
            {
                "nodes": float(nodes),
                "seconds": elapsed,
                "nodes_per_second": nodes / elapsed,
            }
        )
    return {
        "calls_per_sample": calls,
        "repetitions": repetitions,
        "median_seconds": statistics.median(sample["seconds"] for sample in samples),
        "median_nodes_per_second": statistics.median(
            sample["nodes_per_second"] for sample in samples
        ),
        "samples": samples,
    }


def run_benchmarks(args: argparse.Namespace) -> Dict[str, object]:
    workloads: Dict[str, Tuple[Callable[[], int], int]] = {}
    if args.workload in {"all", "visible"}:
        game = _visible_fixture()

        def visible(game: cs.Game = game) -> int:
            result = cs.solve_visible_only_winner_cpp(
                game,
                max_nodes=100,
                time_limit_seconds=0.0,
            )
            return int(result["stats"]["nodes"])

        workloads["visible_only"] = (visible, args.visible_calls)
    if args.workload in {"all", "reveal"}:
        game = _reveal_fixture()

        def reveal(game: cs.Game = game) -> int:
            result = cs.solve_reveal_verified_mate_cpp(
                game,
                attacker=1,
                depth=1,
                max_nodes=0,
                time_limit_seconds=0.0,
                include_proof_dag=False,
            )
            return int(result["stats"]["nodes"])

        workloads["reveal_verified"] = (reveal, args.reveal_calls)

    results = {
        name: _sample(
            operation,
            calls=calls,
            repetitions=args.repetitions,
        )
        for name, (operation, calls) in workloads.items()
    }
    return {
        "schema": "csplendor_solver_benchmark_v1",
        "workloads": results,
        "peak_rss_kib": int(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss),
    }


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--workload",
        choices=("all", "visible", "reveal"),
        default="all",
    )
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--visible-calls", type=int, default=200)
    parser.add_argument("--reveal-calls", type=int, default=20)
    return parser


def main() -> int:
    args = build_parser().parse_args()
    if args.repetitions <= 0:
        raise SystemExit("--repetitions must be positive")
    print(json.dumps(run_benchmarks(args), indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
