"""Depth sweeps of the reveal-verified mate search (doc/mate_usage.md「深さ掃引」).

The sweeps run in C++ (``src/exact_mate_search.h``); this module checks the
Python arguments, adds the format and the USI strings.
"""

from __future__ import annotations

from typing import Any, Optional

from ._csplendor import (
    Game,
    MateSearchCancellationToken,
    mate_anytime_search_cpp,
    mate_depth_search_cpp,
)
from .api.usi_kifu import action_to_usi

MATE_DEPTH_SEARCH_FORMAT = "csplendor_mate_depth_search_v1"
MATE_ANYTIME_SEARCH_FORMAT = "csplendor_mate_anytime_search_v1"


def _check_range(attacker: int, min_depth: int, max_depth: int) -> None:
    if attacker not in (0, 1):
        raise ValueError("attacker must be 0 or 1")
    if min_depth < 0 or max_depth < min_depth:
        raise ValueError("depth range must satisfy 0 <= min_depth <= max_depth")


def _legal_codes(game: Game) -> set[int]:
    return {int(action.pack()) for action in game.legal_actions}


def _add_usi(game: Game, result: dict[str, Any], *keys: str) -> dict[str, Any]:
    """Fill ``<key>_usi`` for each action code in ``keys`` that is legal at the root."""
    codes = {key: result[key] for key in keys if result[key] is not None}
    if codes:
        legal = {int(action.pack()): action for action in game.legal_actions}
        for key, code in codes.items():
            if code in legal:
                result[f"{key}_usi"] = action_to_usi(legal[code], game=game)
    return result


def search_reveal_verified_mate_depths(
    game: Game,
    *,
    attacker: int,
    min_depth: int,
    max_depth: int,
    max_nodes: int = 0,
    time_limit_seconds: float = 0.0,
    required_root_action: Optional[int] = None,
    preferred_attacker_actions: Optional[list[int]] = None,
    jobs: int = 1,
    cancellation_token: Optional[MateSearchCancellationToken] = None,
    include_proof_dag: bool = False,
    proof_dag_node_limit: int = 100_000,
    proof_dag_edge_limit: int = 500_000,
    proof_dag_format: str = "compact",
    order_hints: Any = None,
    line_transplant: bool = True,
    no_take_probe: bool = False,
    max_memo_states: int = 0,
) -> dict[str, Any]:
    """Search consecutive mate depths until a sound stopping condition.

    ``max_nodes`` and ``time_limit_seconds`` are cumulative budgets for the
    complete depth range. Only a conclusively refuted depth advances to the
    next; a mate, an undecided depth or ``max_depth`` stops the sweep. A
    restricted probe (``order_hints`` with ``attacker_restrict_top_k > 0``, or
    ``no_take_probe``) refutes nothing: a failed depth is ``inconclusive``
    and ``exact`` is False. The sweep stops at once with a permanent
    no-mate certificate (a finished game the attacker did not win, or a
    score ceiling below 15). ``jobs`` is the threads of every depth's search
    (0 = ``default_mate_jobs()``); the verdicts do not depend on it.
    """
    _check_range(attacker, min_depth, max_depth)
    if max_nodes < 0 or time_limit_seconds < 0:
        raise ValueError("search limits must be non-negative")
    if jobs < 0:
        raise ValueError("jobs must be non-negative")
    if proof_dag_node_limit < 0 or proof_dag_edge_limit < 0:
        raise ValueError("proof DAG limits must be non-negative")
    if proof_dag_format not in {"v1", "compact"}:
        raise ValueError("proof_dag_format must be 'v1' or 'compact'")
    if required_root_action is not None:
        if int(game.current_player) != attacker:
            raise ValueError("required_root_action requires attacker to move")
        required_root_action = int(required_root_action)
        if required_root_action not in _legal_codes(game):
            raise ValueError("required_root_action must be legal in the root state")
    result = mate_depth_search_cpp(
        game,
        attacker=attacker,
        min_depth=min_depth,
        max_depth=max_depth,
        max_nodes=max_nodes,
        time_limit_seconds=time_limit_seconds,
        required_root_action=required_root_action,
        preferred_attacker_actions=[int(code) for code in preferred_attacker_actions or []],
        jobs=jobs,
        cancellation_token=cancellation_token,
        include_proof_dag=include_proof_dag,
        proof_dag_node_limit=proof_dag_node_limit,
        proof_dag_edge_limit=proof_dag_edge_limit,
        proof_dag_format=proof_dag_format,
        order_hints=order_hints,
        line_transplant=line_transplant,
        no_take_probe=no_take_probe,
        max_memo_states=max_memo_states,
    )
    result = {"format": MATE_DEPTH_SEARCH_FORMAT, **result}
    return _add_usi(game, result, "winning_root_action", "required_root_action")


def search_reveal_verified_mate_anytime(
    game: Game,
    *,
    attacker: int,
    min_depth: int,
    max_depth: int,
    max_nodes: int = 0,
    time_limit_seconds: float = 0.0,
    required_root_action: Optional[int] = None,
    preferred_attacker_actions: Optional[list[int]] = None,
    jobs: int = 1,
    cancellation_token: Optional[MateSearchCancellationToken] = None,
    order_hints: Any = None,
    line_transplant: bool = True,
    no_take_probe: bool = False,
    max_memo_states: int = 0,
) -> dict[str, Any]:
    """Search progressively deeper for a sound mate without proving minimality.

    Each depth receives the remaining budget divided by the depths left.
    Failure to prove a depth is inconclusive and the next depth is tried:
    only a positive mate certificate is actionable, a negative result never
    becomes a no-mate claim (the latency-oriented mode for an AI).
    """
    _check_range(attacker, min_depth, max_depth)
    if max_nodes < 0 or time_limit_seconds < 0 or jobs < 0:
        raise ValueError("search limits and jobs must be non-negative")
    if required_root_action is not None:
        required_root_action = int(required_root_action)
        if int(game.current_player) != attacker:
            raise ValueError("required_root_action requires attacker to move")
        if required_root_action not in _legal_codes(game):
            raise ValueError("required_root_action must be legal in the root state")
    result = mate_anytime_search_cpp(
        game,
        attacker=attacker,
        min_depth=min_depth,
        max_depth=max_depth,
        max_nodes=max_nodes,
        time_limit_seconds=time_limit_seconds,
        required_root_action=required_root_action,
        preferred_attacker_actions=[int(code) for code in preferred_attacker_actions or []],
        jobs=jobs,
        cancellation_token=cancellation_token,
        order_hints=order_hints,
        line_transplant=line_transplant,
        no_take_probe=no_take_probe,
        max_memo_states=max_memo_states,
    )
    result = {"format": MATE_ANYTIME_SEARCH_FORMAT, **result}
    return _add_usi(game, result, "winning_root_action")


__all__ = [
    "MATE_ANYTIME_SEARCH_FORMAT",
    "MATE_DEPTH_SEARCH_FORMAT",
    "search_reveal_verified_mate_anytime",
    "search_reveal_verified_mate_depths",
]
