"""Bit-identical baseline of the engine as dlsplendor and the site use it (doc/refactoring_plan_v3.md 段 0).

Recorded at 2a83cc1, before the refactoring. A change that alters these numbers is not a refactoring:
it is a behaviour change and needs its own reason (then regenerate with ``python tests/test_engine_golden.py``).
"""

import hashlib
import json
import sys
from pathlib import Path

import numpy as np
import pytest

import csplendor as cs

GOLDEN = Path(__file__).parent / "data" / "engine_golden_2a83cc1.json"


def _pick(codes, seed, ply):
    """Deterministic, platform-independent choice of a legal action."""
    return (seed * 2654435761 + ply * 40503) % len(codes)


def _greedy(actions, seed, ply):
    """Buy the most valuable affordable card, else a pseudo-random action: games reach realistic endings."""
    buys = [i for i, a in enumerate(actions) if a.type == cs.ActionType.PURCHASE]
    if buys:
        return max(buys, key=lambda i: (cs.get_card(actions[i].card_id).points, -i))
    return _pick(actions, seed, ply)


def _self_play(seed, plies=400, greedy=False):
    """Positions of one game (every legal decision, pending returns and nobles included)."""
    game = cs.Game(seed=seed)
    positions = []
    for ply in range(plies):
        if game.is_game_over():
            break
        positions.append(game.clone())
        actions = game.legal_actions
        index = _greedy(actions, seed, ply) if greedy else _pick(actions, seed, ply)
        assert game.apply(actions[index], True)
    positions.append(game.clone())
    return positions


DIGEST_SEEDS = (1, 2, 3, 4, 5, 6)


def _rules_digest():
    """Legal codes, V5 ids and the 196 canonical features of both observers at every position."""
    digest = hashlib.sha256()
    plies = 0
    for seed in DIGEST_SEEDS:
        for game in _self_play(seed):
            plies += 1
            codes = [int(c) for c in game.legal_action_codes]
            ids = [int(cs.ActionEncoderV5.encode(a, game)) for a in game.legal_actions]
            digest.update(np.asarray(codes, dtype=np.uint64).tobytes())
            digest.update(np.asarray(ids, dtype=np.int64).tobytes())
            digest.update(np.asarray([game.current_player, game.winner, int(game.is_game_over())],
                                     dtype=np.int64).tobytes())
            for observer in (0, 1):
                features = cs.StateEncoder.encode_canonical(game, game.current_player, observer)
                digest.update(np.asarray(features, dtype=np.float32).tobytes())
    return {"plies": plies, "sha256": digest.hexdigest()}


def _model_input_digest():
    """The 316-dim network input (V3 search leaf layout) for both players at every position."""
    digest = hashlib.sha256()
    rows = 0
    for seed in DIGEST_SEEDS:
        snapshots = [game.serialize_snapshot() for game in _self_play(seed)]
        data = np.frombuffer(b"".join(snapshots), dtype=np.uint8)
        offsets = np.cumsum([0] + [len(s) for s in snapshots]).astype(np.int64)
        for player in (0, 1):
            players = np.full(len(snapshots), player, dtype=np.int8)
            features = cs.StateEncoder.encode_snapshots(data, offsets, players)
            assert features.shape == (len(snapshots), 316)
            digest.update(np.ascontiguousarray(features, dtype=np.float32).tobytes())
            rows += len(snapshots)
    return {"rows": rows, "sha256": digest.hexdigest()}


def _net(features, ids, offsets, slots):
    """Deterministic pseudo-network (only exactly rounded arithmetic, no libm)."""
    priors = np.empty(len(ids), dtype=np.float32)
    values = np.empty(len(slots), dtype=np.float32)
    for row in range(len(slots)):
        a, b = offsets[row], offsets[row + 1]
        s = features[row].astype(np.float64).sum()
        h = np.mod(s * 12.9898 + ids[a:b] * 0.37, 1.0)
        p = (h + 1e-3).astype(np.float32)
        priors[a:b] = p / p.sum()
        values[row] = np.float32((np.mod(s * 3.1, 1.0) - 0.5) * 1.2)
    return priors, values


def _production_config(variant):
    """dlsplendor's SearchConfig defaults, and the site's SEARCH_DEFAULTS (engine/ai.mjs)."""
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


SEARCH_VARIANTS = (("dlsplendor", 21), ("site", 22))


def _search_trace(variant, seed, plies=16):
    """Self-play with tree reuse, one slot per observer, as dlsplendor and the site drive it (no root noise)."""
    config = _production_config(variant)
    session = cs.V3SearchSession(config)
    game = cs.Game(seed=seed)
    slots, root_ply, actions, rows = {}, {}, [], []
    for ply in range(plies):
        if game.is_game_over():
            break
        observer = game.current_player
        search_seed = 1000 * seed + ply
        if observer not in slots:
            slots[observer] = session.add_game(game, observer, search_seed, False, config.num_simulations)
            reused = False
        else:
            reused = session.advance_game(slots[observer], game, actions[root_ply[observer]:], observer,
                                          search_seed, False, config.num_simulations)
        slot = slots[observer]
        root_ply[observer] = len(actions)
        while not session.done(slot):
            features, ids, offsets, batch_slots = session.collect()
            if len(batch_slots) == 0:
                break
            session.apply(ids, offsets, *_net(features, ids, offsets, batch_slots))
        visits = {str(k): int(v) for k, v in session.root_visits(slot).items()}
        rows.append({
            "reused": bool(reused),
            "visits": visits,
            "values": {str(k): np.float32(v).tobytes().hex() for k, v in session.root_action_values(slot).items()},
            "root_value": np.float32(session.root_value(slot)).tobytes().hex(),
        })
        action = min(visits, key=lambda a: (-visits[a], int(a)))
        game.apply(cs.ActionEncoderV5.decode_and_match(int(action), game))
        actions.append(int(action))
    return rows


MATE_SEEDS = (31, 32, 33, 34, 35, 36, 37, 38)


def _mate_positions():
    """Late positions of greedy games: the side to move is close to 15 points."""
    positions = []
    for seed in MATE_SEEDS:
        games = [g for g in _self_play(seed, greedy=True) if not g.is_game_over()]
        late = [g for g in games if g.board.get_player(g.current_player).points >= 10]
        positions.extend(late[:: max(1, len(late) // 4)][:4])
    return positions


def _mate_rows():
    rows = []
    for game in _mate_positions():
        attacker = game.current_player
        for depth in (1, 2, 3):
            for exact in (False, True):
                r = cs.solve_reveal_verified_mate_cpp(
                    game, attacker=attacker, depth=depth, max_nodes=100000, exact_reveal_search=exact,
                    max_memo_states=1 << 16, jobs=1)
                rows.append({
                    "depth": depth, "exact": exact, "proven": bool(r["proven"]),
                    "unknown_reason": r["unknown_reason"], "nodes": int(r["stats"]["nodes"]),
                    "line": [[int(s["action_code"]), s["reveal_card"]] for s in r["line"]],
                })
        d = cs.search_reveal_verified_mate_depths(game, attacker=attacker, min_depth=1, max_depth=3,
                                                  max_nodes=200000, max_memo_states=1 << 16)
        rows.append({"sweep": d.get("status"), "mate_depth": d.get("mate_depth")})
    return rows


def _compute():
    return {
        "rules": _rules_digest(),
        "model_input": _model_input_digest(),
        "search": {f"{v}-{s}": _search_trace(v, s) for v, s in SEARCH_VARIANTS},
        "mate": _mate_rows(),
    }


@pytest.fixture(scope="module")
def golden():
    return json.loads(GOLDEN.read_text())


def test_rules_and_features_are_unchanged(golden):
    assert _rules_digest() == golden["rules"]


def test_model_input_is_unchanged(golden):
    assert _model_input_digest() == golden["model_input"]


# opponent_redeterminization reshuffles the decks with std::shuffle, whose algorithm differs between
# standard libraries (libstdc++, libc++, MSVC, and the site's Emscripten libc++). The trace is recorded
# with libstdc++; doc/refactoring_plan_v3.md 段 2 replaces it with a portable shuffle.
@pytest.mark.skipif(not sys.platform.startswith("linux"),
                    reason="std::shuffle differs between standard libraries (trace recorded with libstdc++)")
@pytest.mark.parametrize("variant,seed", SEARCH_VARIANTS)
def test_production_search_is_unchanged(golden, variant, seed):
    assert _search_trace(variant, seed) == golden["search"][f"{variant}-{seed}"]


def test_mate_verdicts_nodes_and_lines_are_unchanged(golden):
    assert _mate_rows() == golden["mate"]


if __name__ == "__main__":
    GOLDEN.write_text(json.dumps(_compute(), indent=1, sort_keys=True) + "\n")
    sys.exit(0)
