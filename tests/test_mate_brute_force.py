"""The mate search against plain game transitions (doc/refactoring_plan_v3.md §2, the verdict layer).

A PROVEN verdict claims a win against every reply in every hidden world, so it must hold in the real
game, played out by ``Game.apply`` with the repetition draw, the final round and the pending
decisions. Golden data would freeze a wrong verdict; this layer is what checks a fix.
"""

from __future__ import annotations

import pytest

import csplendor as cs
from tests.test_engine_golden import _self_play
from tests.test_mate_last_reply_cut import (
    ATTACKER_12_WITH_RESERVED_3,
    L1_ZERO,
    L2_THREE_BLUE,
    L2_THREE_RED,
    RICH,
    _position,
)


def _child(game, action):
    child = game.clone()
    assert child.apply(action, True)
    return child


def wins(game, attacker, depth):
    """True iff the attacker forces a win within ``depth`` of its own moves (a move includes its
    pending return and noble choice)."""
    if game.is_game_over():
        return game.winner == attacker
    if game.current_player == attacker:
        if depth == 0:
            return False
        return any(wins_after_attacker_move(_child(game, a), attacker, depth)
                   for a in game.legal_actions)
    return all(wins(_child(game, a), attacker, depth) for a in game.legal_actions)


def wins_after_attacker_move(game, attacker, depth):
    if not game.is_game_over() and game.current_player == attacker:  # pending decision
        return any(wins_after_attacker_move(_child(game, a), attacker, depth)
                   for a in game.legal_actions)
    return wins(game, attacker, depth - 1)


def _solve(game, attacker, depth, **kwargs):
    return cs.solve_reveal_verified_mate_cpp(
        game, attacker=attacker, depth=depth, max_nodes=300_000,
        exhaustive_attacker_actions=True, **kwargs)


def _late_positions():
    positions = []
    for seed in range(40, 64):
        for game in _self_play(seed, greedy=True):
            if not game.is_game_over() and game.board.get_player(game.current_player).points >= 10:
                positions.append(game)
    return positions[::2]


@pytest.mark.parametrize("exact", [False, True])
def test_every_depth_one_proof_holds_in_the_real_game(exact):
    checked = proven = 0
    for game in _late_positions():
        attacker = game.current_player
        result = _solve(game, attacker, 1, exact_reveal_search=exact)
        checked += 1
        if result["proven"]:
            proven += 1
            assert wins(game, attacker, 1), game.to_snapshot() if hasattr(game, "to_snapshot") else game
    assert checked >= 20 and proven >= 5


@pytest.mark.parametrize("exact", [False, True])
def test_every_root_action_proof_holds_in_the_real_game(exact):
    """``required_root_action``: the verdict is about that move, not about the position."""
    checked = 0
    for game in _late_positions()[:12]:
        attacker = game.current_player
        for action, code in zip(game.legal_actions, game.legal_action_codes):
            result = _solve(game, attacker, 1, exact_reveal_search=exact, required_root_action=int(code))
            if result["proven"]:
                assert wins_after_attacker_move(_child(game, action), attacker, 1), int(code)
            checked += 1
    assert checked >= 100


# The token exchange of tests/test_repetition_draw.py: both players hold 10 tokens and give back
# what they take, so each exchange repeats the position.
def _repetition_position():
    game = _position(mover=0, p0=dict(ATTACKER_12_WITH_RESERVED_3, gems=[3, 3, 2, 1, 0, 1]),
                     p1=dict(gems=[0, 1, 2, 2, 4, 1]))
    game.board.bank = [1, 0, 0, 1, 0, 3]
    return game


def _exchange(game):
    return next(a for a in game.legal_actions if a.is_token_noop())


def test_the_last_reply_cut_leaves_a_repetition_draw_to_the_defender():
    """After five exchanges the defender's next exchange is the 4th occurrence: a draw, not a mate."""
    game = _repetition_position()
    for _ in range(5):
        assert game.apply(_exchange(game), True)
    assert game.current_player == 1 and game.board.repetition_count == 3
    assert not wins(game, 0, 1)
    for exact in (False, True):
        assert not _solve(game, 0, 1, exact_reveal_search=exact)["proven"]


def test_a_repetition_draw_inside_the_search_refutes_the_exchange():
    game = _repetition_position()
    for _ in range(4):
        assert game.apply(_exchange(game), True)
    exchange = next(int(c) for a, c in zip(game.legal_actions, game.legal_action_codes) if a.is_token_noop())
    assert not wins_after_attacker_move(_child(game, _exchange(game)), 0, 2)
    for exact in (False, True):
        assert not _solve(game, 0, 2, exact_reveal_search=exact, required_root_action=exchange)["proven"]


def _final_round_root():
    """Final round, P1 (13 points) to move: buying the 3-point red card wins, anything else loses."""
    game = _position(mover=0, p0=ATTACKER_12_WITH_RESERVED_3, p1=dict(points=13, bonuses=RICH),
                     visible=[L1_ZERO, [L2_THREE_RED, -1, -1, -1], [-1] * 4])
    buy = next(a for a in game.legal_actions
               if a.type == cs.ActionType.PURCHASE and a.card_id == L2_THREE_BLUE)
    assert game.apply(buy, True)
    assert game.board.final_round and game.current_player == 1
    return game


def test_a_final_round_root_honours_the_required_action():
    game = _final_round_root()
    take = next(int(c) for a, c in zip(game.legal_actions, game.legal_action_codes)
                if a.type == cs.ActionType.TAKE_DIFFERENT)
    buy = next(int(c) for a, c in zip(game.legal_actions, game.legal_action_codes)
               if a.type == cs.ActionType.PURCHASE and a.card_id == L2_THREE_RED)
    for exact in (False, True):
        assert not _solve(game, 1, 1, exact_reveal_search=exact, required_root_action=take)["proven"]
        assert _solve(game, 1, 1, exact_reveal_search=exact, required_root_action=buy)["proven"]
    sweep = cs.search_reveal_verified_mate_depths(game, attacker=1, min_depth=1, max_depth=1,
                                                  required_root_action=take)
    assert sweep["status"] != "mate"


@pytest.mark.parametrize("dag_format", ["v1", "compact"])
def test_the_final_round_proof_dag_follows_a_pending_return(dag_format):
    """The defender holds 10 tokens, so its gold reservation in the final round asks for a return."""
    game = _position(mover=0, p0=ATTACKER_12_WITH_RESERVED_3, p1=dict(gems=[2, 2, 2, 2, 2, 0]))
    for exact in (False, True):
        result = _solve(game, 0, 1, exact_reveal_search=exact, include_proof_dag=True,
                        proof_dag_format=dag_format)
        assert result["proven"]
        dag = result["proof_dag"]
        assert dag["complete"] and dag["validated"], dag.get("omitted_reason")
