#!/usr/bin/env python3
"""Fixed engine workloads for the CI performance checks (doc/performance_ci.md).

  run <workload>                     prepare and run one workload (cachegrind counts this process)
  prepare <workload>                 only prepare it: its count is subtracted from the run's
  rss <workload>                     run one workload, print its peak RSS growth in KiB (Linux)
  compare --base DIR --head DIR      count instructions of every workload in both trees

Both sides run this file from the head tree, so the workloads are identical; only the
imported csplendor differs.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

WORKLOADS = ("v3_dlsplendor", "v3_site", "mate", "rules", "encode")


def _greedy_game(cs, seed, plies=400):
    """Positions of one greedy self-play game (buy the most valuable card, else a fixed pick)."""
    game = cs.Game(seed=seed)
    positions = []
    for ply in range(plies):
        if game.is_game_over():
            break
        positions.append(game.clone())
        actions = game.legal_actions
        game.apply(actions[_greedy_index(cs, actions, seed, ply)], True)
    return positions


def _greedy_index(cs, actions, seed, ply):
    """Buy the most valuable affordable card, else a fixed pseudo-random action."""
    buys = [i for i, a in enumerate(actions) if a.type == cs.ActionType.PURCHASE]
    if buys:
        return max(buys, key=lambda i: (cs.get_card(actions[i].card_id).points, -i))
    return (seed * 2654435761 + ply * 40503) % len(actions)


def _config(cs, variant):
    """dlsplendor's SearchConfig defaults and the site's SEARCH_DEFAULTS (as tests/test_engine_golden.py)."""
    config = cs.V3SearchConfig()
    config.c_puct = 1.5
    config.fpu_reduction = 0.2
    config.virtual_loss = 1.0
    config.determinization = True
    config.opponent_redeterminization = True
    config.dynamic_cpuct = True
    config.dynamic_cpuct_variance_floor = 0.25
    config.dynamic_cpuct_min_scale = 0.5
    config.dynamic_cpuct_max_scale = 1.5
    if variant == "dlsplendor":
        config.num_simulations, config.leaf_batch_size = 200, 128
    else:
        config.num_simulations, config.leaf_batch_size = 800, 8
    return config


def _uniform_net(np, ids, offsets, rows):
    counts = np.diff(offsets)
    priors = np.repeat((1.0 / np.maximum(counts, 1)).astype(np.float32), counts)
    return priors, np.zeros(rows, dtype=np.float32)


def _search(np, session, slots):
    while not all(session.done(slot) for slot in slots):
        _features, ids, offsets, batch = session.collect()
        if len(batch) == 0:
            break
        session.apply(ids, offsets, *_uniform_net(np, ids, offsets, len(batch)))


def _prepare(name):
    """Inputs of a workload, built before the measured part. It also pays the engine's one-time lazy
    initialization (V5 tables), so the subtracted prepare-only count includes it on both sides."""
    import numpy as np

    import csplendor as cs

    warm = cs.Game(seed=0)
    cs.ActionEncoderV5.legal_action_ids(warm)
    cs.StateEncoder.encode_numpy(warm, 0)
    if name == "v3_dlsplendor":
        return cs, np, [cs.Game(seed=100 + i) for i in range(64)]
    if name == "v3_site":
        return cs, np, cs.Game(seed=22)
    if name == "mate":
        positions = []
        for seed in range(31, 39):
            late = [g for g in _greedy_game(cs, seed)
                    if 7 <= g.board.get_player(g.current_player).points <= 11]
            positions.extend(late[::3][:3])
        return cs, np, positions
    if name == "rules":
        return cs, np, None
    if name == "encode":
        snapshots = [g.serialize_snapshot() for seed in (1, 2, 3) for g in _greedy_game(cs, seed)]
        data = np.frombuffer(b"".join(snapshots), dtype=np.uint8)
        offsets = np.cumsum([0] + [len(s) for s in snapshots]).astype(np.int64)
        return cs, np, (data, offsets, np.zeros(len(snapshots), dtype=np.int8))
    raise SystemExit(f"unknown workload: {name}")


def _run(name, cs, np, inputs):
    if name == "v3_dlsplendor":
        config = _config(cs, "dlsplendor")
        for ply in range(2):
            session = cs.V3SearchSession(config)
            slots = [session.add_game(g, g.current_player, 1000 * i + ply, False, config.num_simulations)
                     for i, g in enumerate(inputs)]
            _search(np, session, slots)
            for game, slot in zip(inputs, slots):
                visits = session.root_visits(slot)
                action = min(visits, key=lambda a: (-visits[a], int(a)))
                game.apply(cs.ActionEncoderV5.decode_and_match(int(action), game))
    elif name == "v3_site":
        config = _config(cs, "site")
        session = cs.V3SearchSession(config)
        game = inputs
        slots, root_ply, played = {}, {}, []
        for ply in range(24):
            if game.is_game_over():
                break
            observer = game.current_player
            if observer in slots:
                session.advance_game(slots[observer], game, played[root_ply[observer]:], observer,
                                     22000 + ply, False, config.num_simulations)
            else:
                slots[observer] = session.add_game(game, observer, 22000 + ply, False,
                                                   config.num_simulations)
            root_ply[observer] = len(played)
            _search(np, session, [slots[observer]])
            # Greedy moves keep the game realistic (a uniform network ends it early by repetition).
            actions = game.legal_actions
            action = actions[_greedy_index(cs, actions, 22, ply)]
            played.append(int(cs.ActionEncoderV5.encode(action, game)))
            game.apply(action, True)
    elif name == "mate":
        for game in inputs:
            cs.solve_reveal_verified_mate_cpp(game, attacker=game.current_player, depth=5,
                                              max_nodes=50_000, exact_reveal_search=True,
                                              max_memo_states=1 << 20, jobs=1)
    elif name == "rules":
        for seed in range(300):
            game = cs.Game(seed=seed)
            for ply in range(300):
                if game.is_game_over():
                    break
                codes = game.legal_action_codes
                game.apply_action_code_trusted(codes[(seed * 7 + ply * 13) % len(codes)], False)
    elif name == "encode":
        data, offsets, players = inputs
        for _ in range(10):
            for player in (0, 1):
                players[:] = player
                cs.StateEncoder.encode_snapshots(data, offsets, players)


def _status_kib(field):
    with open("/proc/self/status", encoding="ascii") as status:
        for line in status:
            if line.startswith(field + ":"):
                return int(line.split()[1])
    raise RuntimeError(field)


def _instructions(tree, command, name, valgrind):
    # One BLAS thread: idle BLAS threads spin and make the count differ from run to run.
    env = dict(os.environ, PYTHONPATH=str(tree), PYTHONHASHSEED="0",
               OPENBLAS_NUM_THREADS="1", OMP_NUM_THREADS="1", MKL_NUM_THREADS="1")
    result = subprocess.run(
        [valgrind, "--tool=cachegrind", "--cache-sim=no", "--cachegrind-out-file=/dev/null",
         sys.executable, str(Path(__file__).resolve()), command, name],
        env=env, capture_output=True, text=True, check=False)
    match = re.search(r"I\s+refs:\s+([\d,]+)", result.stderr)
    if result.returncode != 0 or match is None:
        return None
    return int(match.group(1).replace(",", ""))


def compare(base, head, threshold, valgrind):
    counts = {}
    for tree in (base, head):
        for name in WORKLOADS:
            total = _instructions(tree, "run", name, valgrind)
            setup = _instructions(tree, "prepare", name, valgrind)
            counts[tree, name] = None if total is None or setup is None else total - setup
    lines = ["| 処理 | 比べる元 | 今 | 比 |", "|---|---:|---:|---:|"]
    worse = []
    for name in WORKLOADS:
        a, b = counts[base, name], counts[head, name]
        if a is None or b is None:
            shown = ["—" if count is None else f"{count:,}" for count in (a, b)]
            lines.append(f"| {name} | {shown[0]} | {shown[1]} | 比べられない |")
            continue
        ratio = b / a
        lines.append(f"| {name} | {a:,} | {b:,} | {ratio:.3f} |")
        if ratio > 1 + threshold / 100:
            worse.append(f"{name} +{(ratio - 1) * 100:.1f}%")
    report = "\n".join(["## 命令数（cachegrind、準備の分を引いた処理の本体）", ""] + lines) + "\n"
    print(report)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as out:
            out.write(report)
    for item in worse:
        print(f"::warning title=命令数の増加::{item}（閾値 +{threshold}%、doc/performance_ci.md）")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    for command in ("run", "prepare", "rss"):
        sub.add_parser(command).add_argument("workload", choices=WORKLOADS)
    cmp = sub.add_parser("compare")
    cmp.add_argument("--base", type=Path, required=True)
    cmp.add_argument("--head", type=Path, required=True)
    cmp.add_argument("--threshold", type=float, default=3.0, help="warn above this growth in percent")
    cmp.add_argument("--valgrind", default="valgrind")
    args = parser.parse_args()
    if args.command == "compare":
        compare(args.base.resolve(), args.head.resolve(), args.threshold, args.valgrind)
        return
    cs, np, inputs = _prepare(args.workload)
    if args.command == "prepare":
        return
    before = _status_kib("VmRSS") if args.command == "rss" else 0
    _run(args.workload, cs, np, inputs)
    if args.command == "rss":
        print(_status_kib("VmHWM") - before)


if __name__ == "__main__":
    main()
