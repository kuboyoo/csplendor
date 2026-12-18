"""Public, rule, packed-state, and hash baseline contracts.

These tests deliberately describe the current public behaviour, including the
full-information board hash contract used for game-position identity.
"""

import numpy as np

import csplendor
from csplendor import (
    Action,
    ActionEncoderV3,
    ActionEncoderV5,
    Game,
    PlayerState,
    StateEncoder,
)
from tests.support import reachable_state_corpus

EXPECTED_PUBLIC_EXPORTS = {
    "GemType", "GameEndReason", "ActionType", "Card", "Noble", "Action", "PlayerState",
    "Board", "Game", "get_card", "get_noble", "get_all_cards",
    "get_all_nobles", "ActionEncoderV3", "ActionEncoderV5", "StateEncoder",
    "V3SearchConfig", "V3SearchSession", "v3_semantic_group_id", "v5_semantic_group_id",
    "MateOrderHints",
    "near_mate_probability_cpp",
    "near_mate_search", "NearMateSearchConfig", "NearMateSearchResult",
    "exact_mate_search", "ExactMateSearchConfig", "ExactMateSearchResult",
    "available_memory_bytes", "default_mate_jobs", "physical_core_count",
    "solver_memory_budget_bytes", "resolve_max_memo_states",
    "NEAR_MATE_FORMAT",
    "search_near_mate",
    "root_mate_probe", "RootMateProbeConfig", "RootMateProbeResult",
    "solve_reveal_verified_frontier_cpp", "solve_reveal_verified_mate_cpp",
    "solve_visible_only_winner_cpp", "decode_mate_frontier_state",
    "encode_mate_frontier_state", "expand_mate_frontier",
    "load_mate_frontier_game", "MATE_DEPTH_SEARCH_FORMAT",
    "search_reveal_verified_mate_depths", "MateSearchCancellationToken",
    "MATE_SEARCH_SESSION_FORMAT", "MateSearchSession",
    "MATE_ANYTIME_SEARCH_FORMAT", "search_reveal_verified_mate_anytime",
}


# Fixed-seed action-code corpus.  The list order is observable through
# legal_action_code_at, apply_legal_action_index, random modulo selection, and
# the encoders' first-match behaviour.
GOLDEN_ACTION_CODES_SEED_42 = [
    168, 552, 2088, 648, 2184, 2568, 672, 2208, 2592, 2688,
    17, 65, 257, 1025, 4097, 130, 234, 194, 26, 370, 530, 506,
    418, 578, 666, 674, 626, 11, 19, 27,
]
GOLDEN_AFTER_FIRST_ACTION_SEED_42 = [
    168, 552, 2088, 648, 2184, 2568, 672, 2208, 2592, 2688,
    1025, 4097, 130, 234, 194, 26, 370, 530, 506, 418, 578, 666,
    674, 626, 11, 19, 27,
]


def _pack_12bit(values):
    return sum(int(value) << (12 * index) for index, value in enumerate(values))


def test_public_python_surface_and_encoder_result_ownership_contract():
    assert set(csplendor.__all__) == EXPECTED_PUBLIC_EXPORTS

    game = Game(seed=42)
    features = StateEncoder.encode(game)
    assert isinstance(features, list)
    assert len(features) == 196

    for encoder in (ActionEncoderV3, ActionEncoderV5):
        first = encoder.get_action_mask(game)
        snapshot = np.array(first, copy=True)
        assert first.shape == (encoder.ACTION_SIZE,)
        assert first.dtype == np.uint8
        # A later binding return must not overwrite a previously returned mask.
        encoder.get_action_mask(Game(seed=0))
        np.testing.assert_array_equal(first, snapshot)


def test_legal_action_codes_are_golden_and_indexed_in_the_same_order():
    game = Game(seed=42)
    assert list(game.legal_action_codes) == GOLDEN_ACTION_CODES_SEED_42
    assert game.legal_action_count == len(GOLDEN_ACTION_CODES_SEED_42)
    assert [game.legal_action_code_at(i) for i in range(game.legal_action_count)] == GOLDEN_ACTION_CODES_SEED_42
    assert game.legal_action_code_at(game.legal_action_count) == 0

    assert game.apply_legal_action_index(0, False)
    assert list(game.legal_action_codes) == GOLDEN_AFTER_FIRST_ACTION_SEED_42


def test_generated_actions_are_unique_pack_roundtrippable_and_applicable():
    for game in reachable_state_corpus():
        actions = game.legal_actions
        codes = [int(action.pack()) for action in actions]
        assert codes == list(game.legal_action_codes)
        assert len(codes) == len(set(codes))
        assert game.legal_action_count == len(actions)

        for index, (action, code) in enumerate(zip(actions, codes)):
            assert game.is_legal(action)
            assert Action.unpack(code).pack() == code
            by_action = game.clone_light()
            by_index = game.clone_light()
            assert by_action.apply(action, False)
            assert by_index.apply_legal_action_index(index, False)
            assert by_action.board_hash() == by_index.board_hash()


def test_player_packed_fields_follow_normal_setters_and_board_set_player():
    player = PlayerState()
    player.gems = [1, 2, 3, 4, 5, 6]
    player.bonuses = [2, 3, 4, 5, 6]
    assert player.packed_gems == _pack_12bit([1, 2, 3, 4, 5])
    assert player.packed_bonuses == _pack_12bit([2, 3, 4, 5, 6])

    game = Game(seed=5)
    game.board.set_player(0, player)
    stored = game.board.get_player(0)
    assert stored.packed_gems == _pack_12bit(stored.gems[:5])
    assert stored.packed_bonuses == _pack_12bit(stored.bonuses)


def test_game_gem_transitions_only_update_the_gem_pack():
    game = Game(seed=42)
    before = game.board.get_player(0)
    action = next(action for action in game.legal_actions if action.type == csplendor.ActionType.TAKE_DIFFERENT)
    assert game.apply(action, False)

    after = game.board.get_player(0)
    assert after.packed_gems == _pack_12bit(after.gems[:5])
    assert after.packed_bonuses == before.packed_bonuses


def test_hash_cache_observes_currently_hashed_mutations_and_clone_isolation():
    game = Game(seed=11)
    first = game.board_hash()
    assert game.board_hash() == first  # hot-cache path

    game.board.bank = [3, 4, 4, 4, 4, 5]
    assert game.board_hash() != first

    clone = game.clone_light()
    clone.board.visible = [[-1, -1, -1, -1]] * 3
    assert clone.board_hash() != game.board_hash()


def test_hash_distinguishes_player_points():
    game = Game(seed=11)
    before = game.board_hash()
    player = game.board.get_player(0)
    player.points = 1
    game.board.set_player(0, player)
    assert game.board_hash() != before


def test_hash_distinguishes_deck_order_and_final_round():
    game = Game(seed=11)
    before = game.board_hash()
    decks = game.board.decks
    decks[0][0], decks[0][1] = decks[0][1], decks[0][0]
    game.board.decks = decks
    game.board.final_round = True
    assert game.board_hash() != before


def test_hash_distinguishes_tiebreak_and_hidden_information_state():
    game = Game(seed=11)
    before = game.board_hash()

    player = game.board.get_player(0)
    player.purchased_count = 1
    game.board.set_player(0, player)
    assert game.board_hash() != before

    before = game.board_hash()
    player = game.board.get_player(0)
    hidden = list(player.reserved_is_hidden)
    hidden[0] = True
    player.reserved_is_hidden = hidden
    game.board.set_player(0, player)
    assert game.board_hash() != before

    before = game.board_hash()
    game.board.winner = 0
    assert game.board_hash() != before


def test_observable_hash_uses_all_public_state_but_not_deck_order():
    game = Game(seed=11)
    observer = 0
    before = game.board.observable_hash(observer)

    player = game.board.get_player(0)
    player.points = 1
    player.purchased_count = 1
    game.board.set_player(0, player)
    assert game.board.observable_hash(observer) != before

    before = game.board.observable_hash(observer)
    game.board.final_round = True
    assert game.board.observable_hash(observer) != before

    before = game.board.observable_hash(observer)
    game.board.winner = 0
    assert game.board.observable_hash(observer) != before

    before = game.board.observable_hash(observer)
    game.board.turn = 1
    assert game.board.observable_hash(observer) != before

    before = game.board.observable_hash(observer)
    reordered = game.board.decks
    reordered[0][0], reordered[0][1] = reordered[0][1], reordered[0][0]
    game.board.decks = reordered
    assert game.board.observable_hash(observer) == before


def test_observable_repetition_hash_ignores_only_the_turn_counter():
    game = Game(seed=11)
    observer = 0
    observable_before = game.board.observable_hash(observer)
    repetition_before = game.board.observable_repetition_hash(observer)

    game.board.turn = 7

    assert game.board.observable_hash(observer) != observable_before
    assert game.board.observable_repetition_hash(observer) == repetition_before

    player = game.board.get_player(0)
    player.points = 1
    player.purchased_count = 1
    game.board.set_player(0, player)

    assert game.board.observable_repetition_hash(observer) != repetition_before
