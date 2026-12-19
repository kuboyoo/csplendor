"""Return dicts of the depth sweeps, recorded before they moved to C++ (doc/refactoring_plan_v3.md 段 3).

``search_reveal_verified_mate_depths`` and ``search_reveal_verified_mate_anytime`` were recorded at ae88d07,
while the sweeps were still Python loops over ``solve_reveal_verified_mate_cpp``. The whole dict is compared,
key order included (``json.dumps`` of both), and so are the messages of the rejected arguments.

Time-dependent values:

- every ``elapsed_ms`` is checked to be a non-negative float, then dropped from the comparison;
- a recorded time limit is never reached (60 s, +inf), or never met by construction: NaN stops the exact sweep
  before its first depth (and leaves the anytime sweep unlimited), as it did in Python. A limit that runs out
  during the sweep (50 ms, 1 ns) stops at a point that depends on the machine and its clock resolution, so it is
  only checked for its shape (``test_time_limit_runs_out_during_the_sweep``);
- ``jobs=0`` resolves to ``default_mate_jobs()``, which depends on the machine: it is checked, then replaced by "auto";
- ``jobs=2`` runs depths below 3 on one thread, so it is recorded whole up to depth 2. Deeper parallel searches
  keep only the verdicts (nodes and lines may differ between runs).

Regenerate with ``python tests/test_mate_depth_golden.py`` only for a deliberate change of the return values.
"""

import json
import random
import sys
from pathlib import Path

import pytest

import csplendor as cs
from scripts.mate_solver import load_game_from_usi_text
from tests.test_near_mate_search_parity import _late_position
from tests.test_reveal_verified_solver import (
    BENCH_POSITION,
    _five_move_mate_fixture,
    _root_hints,
    _six_move_mate_fixture,
)

GOLDEN = Path(__file__).parent / "data" / "mate_depth_golden.json"
LONG = 60.0
INT_MAX = 2**31 - 1


def _bench():
    return load_game_from_usi_text(BENCH_POSITION)


def _late(seed):
    game = _late_position(seed)
    assert game is not None
    return game


def _hopeless():
    """The attacker cannot reach 15 points: no card or noble is left for it."""
    game = _late(5)
    board = game.board
    board.visible = [[-1] * 4, [-1] * 4, [-1] * 4]
    board.decks = [[], [], []]
    board.nobles = []
    attacker = int(game.current_player)
    player = board.get_player(attacker)
    player.reserved = [-1, -1, -1]
    player.reserved_is_hidden = [False] * 3
    board.set_player(attacker, player)
    return game


def _finished(seed):
    rng = random.Random(seed)
    game = cs.Game(seed=seed)
    while not game.is_game_over():
        actions = game.legal_actions
        game.apply(actions[rng.randrange(len(actions))], False)
    assert game.board.winner in (0, 1)
    return game


def _legal(game):
    return [int(action.pack()) for action in game.legal_actions]


def _winning(game, attacker, depth):
    raw = cs.solve_reveal_verified_mate_cpp(
        game, attacker=attacker, depth=depth, exhaustive_attacker_actions=True, exact_reveal_search=True)
    assert raw["proven"]
    return int(raw["line"][0]["action_code"])


def _cancelled():
    token = cs.MateSearchCancellationToken()
    token.request_cancel()
    return token


def _cases():
    """(name, function, game factory, keyword factory, full record)."""
    five, six = _five_move_mate_fixture, _six_move_mate_fixture

    def winning_five():
        return _winning(five(), 0, 5)

    def other_five():
        win = winning_five()
        return next(code for code in _legal(five()) if code != win)

    cases = [
        # Mates, refutations and the depth range.
        ("d-five", "depths", five, lambda: dict(attacker=0, min_depth=3, max_depth=5), True),
        ("d-five-from0", "depths", five, lambda: dict(attacker=0, min_depth=0, max_depth=5), True),
        ("d-five-short", "depths", five, lambda: dict(attacker=0, min_depth=1, max_depth=4), True),
        ("d-six", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6), True),
        ("d-six-defender", "depths", six, lambda: dict(attacker=1, min_depth=1, max_depth=2), True),
        ("d-bench3", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, max_memo_states=1 << 16),
         True),
        ("d-bench-defender", "depths", _bench, lambda: dict(attacker=1, min_depth=1, max_depth=2), True),
        # Budgets: a node limit inside a depth, one that runs out exactly between two depths, and time.
        ("d-bench-nodes", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=4, max_nodes=200_000,
                                                          max_memo_states=1 << 16), True),
        ("d-six-nodes", "depths", six, lambda: dict(attacker=0, min_depth=1, max_depth=6, max_nodes=500), True),
        ("d-bench-boundary1", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, max_nodes=1),
         True),
        ("d-bench-boundary2", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, max_nodes=2),
         True),
        ("d-six-long", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6, time_limit_seconds=LONG),
         True),
        ("d-six-inf", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6,
                                                  time_limit_seconds=float("inf")), True),
        ("d-six-nan", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6,
                                                  time_limit_seconds=float("nan")), True),
        ("d-huge-depth", "depths", six, lambda: dict(attacker=0, min_depth=0, max_depth=INT_MAX, max_nodes=3_000),
         True),
        ("d-cancelled", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6,
                                                    cancellation_token=_cancelled()), True),
        # Root restrictions and orderings.
        ("d-required-win", "depths", five, lambda: dict(attacker=0, min_depth=4, max_depth=5,
                                                        required_root_action=winning_five()), True),
        ("d-required-other", "depths", five, lambda: dict(attacker=0, min_depth=4, max_depth=5,
                                                          required_root_action=other_five()), True),
        ("d-preferred", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6,
                                                    preferred_attacker_actions=list(reversed(_legal(six())))), True),
        ("d-no-transplant", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6, line_transplant=False),
         True),
        ("d-small-memo", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, max_memo_states=50),
         True),
        # Proof DAGs.
        ("d-dag-compact", "depths", five, lambda: dict(attacker=0, min_depth=4, max_depth=5, include_proof_dag=True),
         True),
        ("d-dag-v1", "depths", five, lambda: dict(attacker=0, min_depth=4, max_depth=5, include_proof_dag=True,
                                                  proof_dag_format="v1"), True),
        ("d-dag-cut", "depths", six, lambda: dict(attacker=0, min_depth=6, max_depth=6, include_proof_dag=True,
                                                  proof_dag_node_limit=5, proof_dag_edge_limit=7), True),
        # Restricted probes: nothing is refuted.
        ("d-hints", "depths", five, lambda: dict(attacker=0, min_depth=3, max_depth=5,
                                                 order_hints=_root_hints(five(), list(reversed(_legal(five()))))),
         True),
        ("d-hints-top1", "depths", five, lambda: dict(attacker=0, min_depth=3, max_depth=5,
                                                      order_hints=_root_hints(five(), [other_five()], 1)), True),
        ("d-hints-top1-win", "depths", five, lambda: dict(attacker=0, min_depth=3, max_depth=5,
                                                          order_hints=_root_hints(five(), [winning_five()], 1)), True),
        ("d-hints-top1-nodes", "depths", _bench, lambda: dict(
            attacker=0, min_depth=1, max_depth=4, max_nodes=3_000,
            order_hints=_root_hints(_bench(), _legal(_bench())[:1], 1)), True),
        ("d-no-take", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, no_take_probe=True), True),
        ("d-no-take-mate", "depths", six, lambda: dict(attacker=0, min_depth=4, max_depth=6, no_take_probe=True),
         True),
        # Threads.
        ("d-jobs2", "depths", six, lambda: dict(attacker=0, min_depth=1, max_depth=2, jobs=2), True),
        ("d-jobs-auto", "depths", six, lambda: dict(attacker=0, min_depth=1, max_depth=2, jobs=0), True),
        ("d-jobs2-deep", "depths", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, jobs=2,
                                                        max_memo_states=1 << 16), False),
        ("d-jobs2-mate", "depths", six, lambda: dict(attacker=0, min_depth=5, max_depth=6, jobs=2), False),
        # Permanent no-mate certificates and finished games.
        ("d-hopeless", "depths", _hopeless, lambda: dict(attacker=int(_hopeless().current_player), min_depth=1,
                                                         max_depth=2, jobs=0), True),
        ("d-hopeless-other", "depths", _hopeless, lambda: dict(attacker=1 - int(_hopeless().current_player),
                                                               min_depth=1, max_depth=2), True),
        ("d-finished-loser", "depths", lambda: _finished(3), lambda: dict(
            attacker=1 - int(_finished(3).board.winner), min_depth=1, max_depth=3), True),
        ("d-finished-winner", "depths", lambda: _finished(3), lambda: dict(
            attacker=int(_finished(3).board.winner), min_depth=0, max_depth=2), True),
        # Anytime.
        ("a-five", "anytime", five, lambda: dict(attacker=0, min_depth=1, max_depth=5), True),
        ("a-six", "anytime", six, lambda: dict(attacker=0, min_depth=4, max_depth=6), True),
        ("a-bench", "anytime", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3), True),
        ("a-bench-nodes", "anytime", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=4, max_nodes=2_000),
         True),
        ("a-six-nodes", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6, max_nodes=7), True),
        ("a-six-nodes-zero", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6, max_nodes=1), True),
        ("a-six-long", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6, time_limit_seconds=LONG),
         True),
        ("a-six-inf", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6,
                                                   time_limit_seconds=float("inf")), True),
        ("a-six-nan", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6,
                                                   time_limit_seconds=float("nan")), True),
        ("a-huge-depth", "anytime", six, lambda: dict(attacker=0, min_depth=0, max_depth=INT_MAX, max_nodes=5),
         True),
        ("a-cancelled", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=6,
                                                     cancellation_token=_cancelled()), True),
        ("a-required-win", "anytime", five, lambda: dict(attacker=0, min_depth=4, max_depth=5,
                                                         required_root_action=winning_five()), True),
        ("a-required-other", "anytime", five, lambda: dict(attacker=0, min_depth=4, max_depth=5,
                                                           required_root_action=other_five()), True),
        ("a-preferred", "anytime", six, lambda: dict(attacker=0, min_depth=4, max_depth=6,
                                                     preferred_attacker_actions=list(reversed(_legal(six())))), True),
        ("a-hints-top1", "anytime", five, lambda: dict(attacker=0, min_depth=3, max_depth=5,
                                                       order_hints=_root_hints(five(), [winning_five()], 1)), True),
        ("a-no-take", "anytime", six, lambda: dict(attacker=0, min_depth=4, max_depth=6, no_take_probe=True), True),
        ("a-no-transplant", "anytime", six, lambda: dict(attacker=0, min_depth=4, max_depth=6, line_transplant=False),
         True),
        ("a-small-memo", "anytime", _bench, lambda: dict(attacker=0, min_depth=1, max_depth=3, max_memo_states=50),
         True),
        ("a-jobs2", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=2, jobs=2), True),
        ("a-jobs-auto", "anytime", six, lambda: dict(attacker=0, min_depth=1, max_depth=2, jobs=0), True),
        ("a-jobs2-mate", "anytime", six, lambda: dict(attacker=0, min_depth=5, max_depth=6, jobs=2), False),
        ("a-defender", "anytime", six, lambda: dict(attacker=1, min_depth=1, max_depth=2), True),
        ("a-hopeless", "anytime", _hopeless, lambda: dict(attacker=int(_hopeless().current_player), min_depth=1,
                                                          max_depth=2), True),
        ("a-finished-loser", "anytime", lambda: _finished(3), lambda: dict(
            attacker=1 - int(_finished(3).board.winner), min_depth=1, max_depth=3), True),
        ("a-finished-winner", "anytime", lambda: _finished(3), lambda: dict(
            attacker=int(_finished(3).board.winner), min_depth=0, max_depth=2), True),
    ]
    for seed in range(1, 15):
        game = _late_position(seed)
        if game is None:
            continue
        attacker = int(game.current_player)
        for max_nodes in (0, 40):
            cases.append((f"d-late{seed}-{max_nodes}", "depths", lambda s=seed: _late(s),
                          lambda a=attacker, n=max_nodes: dict(attacker=a, min_depth=1, max_depth=3, max_nodes=n,
                                                               max_memo_states=1 << 16), True))
        cases.append((f"a-late{seed}", "anytime", lambda s=seed: _late(s),
                      lambda a=attacker: dict(attacker=a, min_depth=1, max_depth=3, max_memo_states=1 << 16), True))
    return cases


def _errors():
    """(name, function, game factory, keywords) of rejected arguments."""
    five = _five_move_mate_fixture
    base = dict(attacker=0, min_depth=1, max_depth=2)

    def illegal():
        return max(_legal(five())) + 1

    out = []
    for function in ("depths", "anytime"):
        out += [
            (f"{function}-attacker", function, five, lambda: dict(base, attacker=2)),
            (f"{function}-depth-order", function, five, lambda: dict(base, min_depth=3)),
            (f"{function}-depth-negative", function, five, lambda: dict(base, min_depth=-1)),
            (f"{function}-nodes", function, five, lambda: dict(base, max_nodes=-1)),
            (f"{function}-time", function, five, lambda: dict(base, time_limit_seconds=-1.0)),
            (f"{function}-jobs", function, five, lambda: dict(base, jobs=-1)),
            (f"{function}-two", function, five, lambda: dict(base, attacker=2, max_nodes=-1)),
            (f"{function}-required-illegal", function, five, lambda: dict(base, required_root_action=illegal())),
            (f"{function}-required-negative", function, five, lambda: dict(base, required_root_action=-1)),
            (f"{function}-required-u64max", function, five, lambda: dict(base, required_root_action=2**64 - 1)),
            (f"{function}-required-u64over", function, five, lambda: dict(base, required_root_action=2**64)),
            (f"{function}-required-negative-defender", function, five,
             lambda: dict(base, attacker=1, required_root_action=-1)),
            (f"{function}-required-defender", function, five,
             lambda: dict(base, attacker=1, required_root_action=_legal(five())[0])),
        ]
    out += [
        ("depths-dag-nodes", "depths", five, lambda: dict(base, proof_dag_node_limit=-1)),
        ("depths-dag-edges", "depths", five, lambda: dict(base, proof_dag_edge_limit=-1)),
        ("depths-dag-format", "depths", five, lambda: dict(base, proof_dag_format="json")),
        ("depths-dag-format-required", "depths", five,
         lambda: dict(base, proof_dag_format="json", required_root_action=illegal())),
        ("depths-restricted-dag", "depths", five, lambda: dict(base, include_proof_dag=True, no_take_probe=True)),
        ("depths-hints-dag", "depths", five, lambda: dict(
            base, include_proof_dag=True, order_hints=_root_hints(five(), _legal(five()), 1))),
        ("depths-required-restricted-dag", "depths", five, lambda: dict(
            base, include_proof_dag=True, no_take_probe=True, required_root_action=illegal())),
    ]
    return out


FUNCTIONS = {
    "depths": cs.search_reveal_verified_mate_depths,
    "anytime": cs.search_reveal_verified_mate_anytime,
}


def _require_elapsed(result):
    for stats in [result["stats"]] + [attempt["stats"] for attempt in result["attempts"]]:
        assert isinstance(stats["elapsed_ms"], float) and stats["elapsed_ms"] >= 0.0


def _strip_time(value):
    if isinstance(value, dict):
        out = {}
        for key, item in value.items():
            if key == "elapsed_ms":
                assert isinstance(item, float) and item >= 0.0
                continue
            out[key] = _strip_time(item)
        return out
    if isinstance(value, list):
        return [_strip_time(item) for item in value]
    return value


def _verdict(game, result):
    """The parallel sweeps' verdicts, and the consistency of what is left out."""
    assert result["stats"]["nodes"] == sum(a["stats"]["nodes"] for a in result["attempts"])
    if result["winning_root_action"] is not None:
        assert result["winning_root_action"] in _legal(game)
    return {
        "keys": list(result),
        "jobs": result["jobs"],
        "last_completed_depth": result.get("last_completed_depth"),
        "winning_root_action": result["winning_root_action"] is not None,
        "status": result["status"],
        "stop_reason": result["stop_reason"],
        "mate_depth": result["mate_depth"],
        "verified_no_mate_through_depth": result["verified_no_mate_through_depth"],
        "attempts": [[a["depth"], a["status"], a["jobs"]] for a in result["attempts"]],
    }


def _record(function, make_game, make_kwargs, full):
    game = make_game()
    kwargs = make_kwargs()
    before = game.serialize_snapshot()
    result = FUNCTIONS[function](game, **kwargs)
    assert game.serialize_snapshot() == before
    _require_elapsed(result)
    if kwargs.get("jobs") == 0:
        assert result["jobs"] == cs.default_mate_jobs()
        result = dict(result, jobs="auto")
    if not full:
        return _verdict(game, result)
    return _strip_time(result)


def _error(function, make_game, make_kwargs):
    with pytest.raises(Exception) as caught:
        FUNCTIONS[function](make_game(), **make_kwargs())
    return [type(caught.value).__name__, str(caught.value)]


def _compute():
    return {
        "results": {name: _record(f, g, k, full) for name, f, g, k, full in _cases()},
        "errors": {name: _error(f, g, k) for name, f, g, k in _errors()},
    }


@pytest.fixture(scope="module")
def golden():
    return json.loads(GOLDEN.read_text(encoding="utf-8"))


def _dump(value):
    return json.dumps(value)


@pytest.mark.parametrize("name, function, make_game, make_kwargs, full", _cases(), ids=lambda v: v
                         if isinstance(v, str) and "-" in v else None)
def test_return_dict_is_unchanged(golden, name, function, make_game, make_kwargs, full):
    assert _dump(_record(function, make_game, make_kwargs, full)) == _dump(golden["results"][name])


@pytest.mark.parametrize("name, function, make_game, make_kwargs", _errors(), ids=lambda v: v
                         if isinstance(v, str) and "-" in v else None)
def test_rejected_arguments_are_unchanged(golden, name, function, make_game, make_kwargs):
    assert _error(function, make_game, make_kwargs) == golden["errors"][name]


def test_every_recorded_case_is_checked(golden):
    assert sorted(golden["results"]) == sorted(name for name, *_ in _cases())
    assert sorted(golden["errors"]) == sorted(name for name, *_ in _errors())


TIME_STOPS = {
    # The exact sweep stops at the first depth that runs out of time.
    "depths": ({"unknown"}, {"cumulative time limit exceeded", "time limit exceeded"}),
    # The anytime sweep goes on to the next depth after a failed one.
    "anytime": ({"no_mate_found"}, {"cumulative time limit exceeded", "max_depth_reached_without_proof"}),
}


@pytest.mark.parametrize("seconds", [0.05, 1e-9])
@pytest.mark.parametrize("function", ["depths", "anytime"])
def test_time_limit_runs_out_during_the_sweep(function, seconds):
    result = FUNCTIONS[function](_bench(), attacker=0, min_depth=1, max_depth=6, time_limit_seconds=seconds)
    statuses, reasons = TIME_STOPS[function]
    assert result["status"] in statuses and result["stop_reason"] in reasons
    assert result["mate_depth"] is None and result["winning_root_action"] is None
    assert result["stats"]["nodes"] == sum(a["stats"]["nodes"] for a in result["attempts"])
    assert result["stats"]["elapsed_ms"] < 5_000


def _write(data):
    """One line per case: small diffs, a small file."""
    parts = []
    for section, cases in data.items():
        rows = ",\n".join(f"  {json.dumps(name)}: {json.dumps(value)}" for name, value in cases.items())
        parts.append(f" {json.dumps(section)}: {{\n{rows}\n }}")
    GOLDEN.write_text("{\n" + ",\n".join(parts) + "\n}\n")


if __name__ == "__main__":
    _write(_compute())
    sys.exit(0)
