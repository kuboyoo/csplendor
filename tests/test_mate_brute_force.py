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
    L2_THREE_WHITE,
    NOBLE_W4K4,
    NOBLE_W4U4,
    RICH,
    _position,
)


def _child(game, action):
    child = game.clone()
    assert child.apply(action, True)
    return child


def wins(game, attacker, depth, fixed=()):
    """True iff the attacker forces a win within ``depth`` of its own moves (a move includes its
    pending return and noble choice). ``fixed`` fixes the first decision of the attacker's next
    turns, as the strict prefix does (doc/mate_usage.md); the pending decisions stay free."""
    if game.is_game_over():
        return game.winner == attacker
    if game.current_player == attacker:
        if depth == 0:
            return False
        return any(wins_after_attacker_move(_child(game, a), attacker, depth, fixed[1:])
                   for a, c in zip(game.legal_actions, game.legal_action_codes)
                   if not fixed or int(c) == fixed[0])
    return all(wins(_child(game, a), attacker, depth, fixed) for a in game.legal_actions)


def wins_after_attacker_move(game, attacker, depth, fixed=()):
    if not game.is_game_over() and game.current_player == attacker:  # pending decision
        return any(wins_after_attacker_move(_child(game, a), attacker, depth, fixed)
                   for a in game.legal_actions)
    return wins(game, attacker, depth - 1, fixed)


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


# Fixed attacker moves (doc/mate_usage.md「攻め側の手の固定」): the verdict is about the fixed
# moves, so no rule may reason about the attacker's other moves.
def _takes_root():
    """P0 (12 points, an affordable 3-point reservation) to move against an empty P1."""
    game = _position(mover=0, p0=ATTACKER_12_WITH_RESERVED_3, p1={})
    take = next(int(c) for a, c in zip(game.legal_actions, game.legal_action_codes)
                if a.type == cs.ActionType.TAKE_DIFFERENT)
    return game, take


def test_a_strict_prefix_of_takes_is_not_a_mate():
    """Two fixed takes leave the attacker at 12: the last-reply cut must not assume its purchase."""
    game, take = _takes_root()
    assert not wins(game, 0, 2, fixed=(take, take))
    assert wins(game, 0, 2, fixed=(take,))
    for exact in (False, True):
        for strict in (dict(strict_preferred_attacker_prefix=2),
                       dict(strict_preferred_attacker_actions=True)):
            result = _solve(game, 0, 2, exact_reveal_search=exact,
                            preferred_attacker_actions=[take, take], **strict)
            assert not result["proven"], strict


@pytest.mark.parametrize("dag_format", ["v1", "compact"])
def test_a_required_root_action_keeps_the_line_and_the_proof_dag(dag_format):
    """Only the root is fixed: the attacker nodes searched again for the line and the DAG are not."""
    game, take = _takes_root()
    for exact in (False, True):
        result = _solve(game, 0, 2, exact_reveal_search=exact, required_root_action=take,
                        include_proof_dag=True, proof_dag_format=dag_format)
        assert result["proven"]
        line = [cs.Action.unpack(e["action_code"]) for e in result["line"]]
        assert int(result["line"][0]["action_code"]) == take
        assert line[-1].type == cs.ActionType.PURCHASE and line[-1].card_id == L2_THREE_BLUE
        dag = result["proof_dag"]
        assert dag["complete"] and dag["validated"], dag.get("omitted_reason")


def _final_round_noble_root():
    """Final round, P1 (10 points) to move: card 63 (3 points) qualifies it for two 3-point
    nobles, and either choice wins."""
    game = _position(mover=0, p0=dict(ATTACKER_12_WITH_RESERVED_3, bonuses=[0, 6, 0, 0, 0]),
                     p1=dict(points=10, bonuses=[3, 4, 0, 0, 4], gems=[6, 0, 0, 0, 0, 0]),
                     visible=[L1_ZERO, [L2_THREE_WHITE, -1, -1, -1], [-1] * 4],
                     nobles=[NOBLE_W4U4, NOBLE_W4K4])
    buy = next(a for a in game.legal_actions
               if a.type == cs.ActionType.PURCHASE and a.card_id == L2_THREE_BLUE)
    assert game.apply(buy, True)
    assert game.board.final_round and game.current_player == 1
    purchase = next(int(c) for a, c in zip(game.legal_actions, game.legal_action_codes)
                    if a.type == cs.ActionType.PURCHASE and a.card_id == L2_THREE_WHITE)
    return game, purchase


def test_a_strict_prefix_leaves_the_pending_noble_choice_free():
    game, purchase = _final_round_noble_root()
    child = _child(game, cs.Action.unpack(purchase))
    assert child.board.waiting_noble
    noble = int(child.legal_action_codes[0])
    assert wins(game, 1, 1, fixed=(purchase,))
    for exact in (False, True):
        for preferred in ([purchase], [purchase, noble]):
            for strict in (dict(strict_preferred_attacker_prefix=len(preferred)),
                           dict(strict_preferred_attacker_actions=True)):
                assert _solve(game, 1, 1, exact_reveal_search=exact,
                              preferred_attacker_actions=preferred, **strict)["proven"]


def _small_late_positions():
    """Late positions where a depth-2 brute force stays cheap."""
    positions = []
    for seed in range(40, 64):
        for game in _self_play(seed, greedy=True):
            if (not game.is_game_over() and len(game.legal_actions) <= 30
                    and game.board.get_player(game.current_player).points >= 10):
                positions.append(game)
    return positions[::2]


def _next_turn_move(game, line, attacker):
    """The first decision of the attacker's second turn on ``line``, or None."""
    game = game.clone()
    opened = 0
    previous = None
    for entry in line:
        player = game.current_player
        if player == attacker and previous != attacker:
            opened += 1
            if opened == 2:
                return int(entry["action_code"])
        previous = player
        if not game.apply_action_code(int(entry["action_code"]), False):
            return None
    return None


@pytest.mark.parametrize("exact", [False, True])
def test_every_depth_two_root_action_proof_holds_in_the_real_game(exact):
    """At depth 2 fixed moves are proven only when they win in the real game; the required root
    action and a one-move strict prefix agree; a position is proven iff one root move is. The
    principal line's two turns fixed as a prefix (against every reply) are checked the same way."""
    checked = prefixes = 0
    for game in _small_late_positions():
        attacker = game.current_player
        position = _solve(game, attacker, 2, exact_reveal_search=exact)
        assert position["unknown_reason"] is None
        any_proven = False
        for action, code in zip(game.legal_actions, game.legal_action_codes):
            code = int(code)
            required = _solve(game, attacker, 2, exact_reveal_search=exact,
                              required_root_action=code)
            prefix = _solve(game, attacker, 2, exact_reveal_search=exact,
                            preferred_attacker_actions=[code], strict_preferred_attacker_prefix=1)
            assert required["unknown_reason"] is None and prefix["unknown_reason"] is None
            assert required["proven"] == prefix["proven"], code
            checked += 1
            if not required["proven"]:
                continue
            any_proven = True
            assert wins_after_attacker_move(_child(game, action), attacker, 2), code
            assert int(required["line"][0]["action_code"]) == code
            second = _next_turn_move(game, required["line"], attacker)
            if second is None:
                continue
            fixed = (code, second)
            both = _solve(game, attacker, 2, exact_reveal_search=exact,
                          preferred_attacker_actions=list(fixed), strict_preferred_attacker_prefix=2)
            assert both["unknown_reason"] is None
            if both["proven"]:
                assert wins(game, attacker, 2, fixed=fixed), fixed
                prefixes += 1
        assert position["proven"] == any_proven
    assert checked >= 200 and prefixes >= 5
