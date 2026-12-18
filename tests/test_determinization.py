import numpy as np

import csplendor as cs


def test_hidden_reserved_card_randomizes_only_from_opponent_perspective():
    game = cs.Game(seed=42)
    reserve_deck = next(
        action for action in game.legal_actions
        if action.type == cs.ActionType.RESERVE_DECK and action.deck_level == 0
    )
    assert game.apply(reserve_deck) is True

    player0 = game.board.get_player(0)
    assert player0.reserved_count == 1
    assert player0.reserved_is_hidden[0] is True
    original_id = int(player0.reserved[0])
    original_level = cs.get_card(original_id).level
    original_observable_hash = game.board.observable_hash(1)

    randomized_ids = set()
    for seed in range(20):
        clone = game.clone()
        clone.board.randomize_hidden_information(1, seed=seed)
        randomized = clone.board.get_player(0)
        new_id = int(randomized.reserved[0])
        randomized_ids.add(new_id)
        assert randomized.reserved_is_hidden[0] is True
        assert cs.get_card(new_id).level == original_level
        assert clone.board.observable_hash(1) == original_observable_hash

    assert int(game.board.get_player(0).reserved[0]) == original_id
    assert len(randomized_ids) > 1


def test_visible_reserved_card_is_not_randomized():
    game = cs.Game(seed=42)
    assert game.apply(next(a for a in game.legal_actions if a.type == cs.ActionType.TAKE_DIFFERENT))

    reserve_visible = next(a for a in game.legal_actions if a.type == cs.ActionType.RESERVE_VISIBLE)
    visible_card_id = int(reserve_visible.card_id)
    assert game.apply(reserve_visible) is True

    player1 = game.board.get_player(1)
    assert player1.reserved_count == 1
    assert player1.reserved_is_hidden[0] is False
    assert int(player1.reserved[0]) == visible_card_id

    for seed in range(10):
        clone = game.clone()
        clone.board.randomize_hidden_information(0, seed=seed)
        assert int(clone.board.get_player(1).reserved[0]) == visible_card_id


def _first_card_id(level: int) -> int:
    return next(card_id for card_id in range(90) if cs.get_card(card_id).level == level)


def _set_hidden_reserve(game: cs.Game, player_index: int, card_id: int) -> None:
    player = game.board.get_player(player_index)
    player.reserved = [card_id, -1, -1]
    player.reserved_is_hidden = [True, False, False]
    game.board.set_player(player_index, player)


def test_hidden_tier_is_part_of_observable_hash() -> None:
    game = cs.Game(seed=42)
    _set_hidden_reserve(game, 0, _first_card_id(1))
    level_one_hash = int(game.board.observable_hash(1))
    level_one_features = np.asarray(
        cs.StateEncoder.encode_canonical(game, 0, 1), dtype=np.float32
    )

    _set_hidden_reserve(game, 0, _first_card_id(2))
    level_two_hash = int(game.board.observable_hash(1))
    level_two_features = np.asarray(
        cs.StateEncoder.encode_canonical(game, 0, 1), dtype=np.float32
    )

    assert level_one_hash != level_two_hash
    assert not np.array_equal(level_one_features, level_two_features)


def test_hidden_card_identity_within_a_tier_is_not_observable() -> None:
    game = cs.Game(seed=42)
    _set_hidden_reserve(game, 0, 40)
    first_hash = int(game.board.observable_hash(1))
    first_features = np.asarray(cs.StateEncoder.encode_canonical(game, 0, 1))

    _set_hidden_reserve(game, 0, 41)
    second_hash = int(game.board.observable_hash(1))
    second_features = np.asarray(cs.StateEncoder.encode_canonical(game, 0, 1))

    assert first_hash == second_hash
    np.testing.assert_array_equal(first_features, second_features)
