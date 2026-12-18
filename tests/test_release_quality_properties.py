"""Deterministic property tests for the public Python release surface.

These tests deliberately use fixed seed corpora instead of a property-test
framework so failures are replayable in minimal PyPI installations.
"""

from __future__ import annotations

import gc
import random

import numpy as np
import pytest

import csplendor as cs


def _player_payload(player):
    return (
        int(player.points),
        tuple(map(int, player.gems)),
        int(player.packed_gems),
        tuple(map(int, player.bonuses)),
        int(player.packed_bonuses),
        int(player.reserved_count),
        tuple(map(int, player.reserved)),
        tuple(map(bool, player.reserved_is_hidden)),
        int(player.purchased_count),
        tuple(map(int, player.purchased_cards)),
        tuple(map(int, player.acquired_nobles)),
    )


def _board_payload(game):
    board = game.board
    return (
        tuple(map(int, board.bank)),
        tuple(tuple(map(int, level)) for level in board.visible),
        tuple(tuple(map(int, level)) for level in board.decks),
        tuple(map(int, board.nobles)),
        tuple(_player_payload(board.get_player(index)) for index in range(2)),
        int(board.current_player),
        int(board.turn),
        bool(board.final_round),
        bool(board.waiting_noble),
        int(board.winner),
    )


def _game_payload(game):
    return (
        _board_payload(game),
        bool(game.simple_payment_mode),
        bool(game.blank_refill_mode),
        int(game.board_hash()),
    )


def _undo_trace(game):
    probe = game.clone()
    trace = []
    while probe.undo():
        trace.append(_game_payload(probe))
    return tuple(trace)


def _card_partition(board):
    cards = []
    for level in board.visible:
        cards.extend(int(card) for card in level if int(card) >= 0)
    for level in board.decks:
        cards.extend(map(int, level))
    for player in board.players:
        cards.extend(int(card) for card in player.reserved if int(card) >= 0)
        cards.extend(map(int, player.purchased_cards))
    return tuple(sorted(cards))


def _assert_reachable_rule_invariants(game):
    board = game.board
    assert board.current_player in (0, 1)
    assert board.winner in (-2, -1, 0, 1)
    # The player to move holds one token above the limit while the
    # post-deck-reservation return is pending.
    assert all(
        sum(map(int, player.gems))
        <= 10 + int(bool(board.waiting_return) and index == int(board.current_player))
        for index, player in enumerate(board.players)
    )
    assert [
        int(board.bank[color])
        + sum(int(player.gems[color]) for player in board.players)
        for color in range(6)
    ] == [4, 4, 4, 4, 4, 5]

    card_ids = []
    for level, cards in enumerate(board.visible, start=1):
        for card_id in map(int, cards):
            if card_id >= 0:
                assert int(cs.get_card(card_id).level) == level
                card_ids.append(card_id)
    for level, cards in enumerate(board.decks, start=1):
        for card_id in map(int, cards):
            assert int(cs.get_card(card_id).level) == level
            card_ids.append(card_id)

    acquired_nobles = []
    for player in board.players:
        reserved = tuple(map(int, player.reserved))
        purchased = tuple(map(int, player.purchased_cards))
        acquired = tuple(map(int, player.acquired_nobles))
        assert int(player.reserved_count) == sum(card >= 0 for card in reserved)
        assert int(player.purchased_count) == len(purchased)
        assert tuple(map(int, player.bonuses)) == tuple(
            sum(int(cs.get_card(card).bonus) == color for card in purchased)
            for color in range(5)
        )
        assert int(player.points) == sum(
            int(cs.get_card(card).points) for card in purchased
        ) + sum(int(cs.get_noble(noble).points) for noble in acquired)
        card_ids.extend(card for card in reserved if card >= 0)
        card_ids.extend(purchased)
        acquired_nobles.extend(acquired)

    assert len(card_ids) == len(set(card_ids))
    if not game.blank_refill_mode:
        assert tuple(sorted(card_ids)) == tuple(range(90))
    all_nobles = tuple(map(int, board.nobles)) + tuple(acquired_nobles)
    assert len(all_nobles) == len(set(all_nobles)) == 3


def _advance(game, rng):
    if game.legal_action_count == 0:
        return False
    return game.apply_random_action(rng.getrandbits(64), False)


def test_fixed_seed_playouts_preserve_all_apply_paths_hashes_and_full_undo():
    """Exercise thousands of reachable transitions with exact rollback."""

    hashes = {}
    checked_plies = 0
    for seed in range(64):
        rng = random.Random(0xC5_0000 + seed)
        game = cs.Game(seed=seed)
        game.simple_payment_mode = bool(seed & 1)
        game.blank_refill_mode = seed % 5 == 0
        snapshots = [_game_payload(game)]
        _assert_reachable_rule_invariants(game)

        for _ in range(96):
            actions = game.legal_actions
            codes = tuple(map(int, game.legal_action_codes))
            assert len(actions) == game.legal_action_count == len(codes)
            assert tuple(int(action.pack()) for action in actions) == codes
            if not actions:
                break

            index = rng.randrange(len(actions))
            action = actions[index]
            code = codes[index]

            via_action = game.clone_light()
            via_code = game.clone_light()
            via_index = game.clone_light()
            assert via_action.apply(action, False)
            assert via_code.apply_action_code(code, False)
            assert via_index.apply_legal_action_index(index, False)
            assert _game_payload(via_action) == _game_payload(via_code)
            assert _game_payload(via_action) == _game_payload(via_index)

            assert game.apply(action, True)
            assert _game_payload(game) == _game_payload(via_action)
            _assert_reachable_rule_invariants(game)
            snapshots.append(_game_payload(game))
            checked_plies += 1

            board_payload = _board_payload(game)
            board_hash = int(game.board_hash())
            previous = hashes.setdefault(board_hash, board_payload)
            assert previous == board_payload
            assert int(game.board_hash()) == board_hash  # cached-hash path
            if game.is_game_over():
                break

        original = _game_payload(game)
        full_clone = game.clone()
        light_clone = game.clone_light()
        assert _game_payload(full_clone) == original
        assert _game_payload(light_clone) == original
        assert light_clone.undo() is False
        if len(snapshots) > 1:
            assert full_clone.undo() is True
            assert _game_payload(game) == original

        for expected in reversed(snapshots[:-1]):
            assert game.undo() is True
            assert _game_payload(game) == expected
        assert game.undo() is False

    assert checked_plies > 4_000


def test_state_encoder_list_and_numpy_match_across_observers_and_canonical_swap():
    checked = 0

    for seed in range(16):
        rng = random.Random(0xFEA7_0000 + seed)
        game = cs.Game(seed=seed)
        for _ in range(40):
            for observer in (-1, 0, 1):
                numpy_features = cs.StateEncoder.encode_numpy(game, observer)
                native_features = np.asarray(
                    cs.StateEncoder.encode(game, observer), dtype=np.float32
                )
                assert native_features.shape == (196,)
                assert np.isfinite(native_features).all()
                np.testing.assert_array_equal(numpy_features, native_features)

                canonical_zero = np.asarray(
                    cs.StateEncoder.encode_canonical(game, 0, observer),
                    dtype=np.float32,
                )
                canonical_one = np.asarray(
                    cs.StateEncoder.encode_canonical(game, 1, observer),
                    dtype=np.float32,
                )
                expected_one = native_features.copy()
                expected_one[6:42] = native_features[42:78]
                expected_one[42:78] = native_features[6:42]
                expected_one[195] = 1.0 - native_features[195]
                np.testing.assert_array_equal(canonical_zero, native_features)
                np.testing.assert_array_equal(canonical_one, expected_one)
                checked += 1

            if game.is_game_over() or not _advance(game, rng):
                break

    assert checked > 1_000


def test_v5_action_encoder_round_trips_reachable_seed_corpus():
    checked_states = 0

    for seed in range(16):
        rng = random.Random(0xAC71_0000 + seed)
        game = cs.Game(seed=seed)
        for _ in range(48):
            mask = np.asarray(cs.ActionEncoderV5.get_action_mask(game), dtype=bool)
            legal_ids = cs.ActionEncoderV5.legal_action_ids(game).tolist()
            assert sorted(legal_ids) == np.flatnonzero(mask).tolist()

            for action_id in legal_ids:
                action = cs.ActionEncoderV5.decode_and_match(action_id, game)
                assert game.is_legal(action)
                assert cs.ActionEncoderV5.encode(action, game) == action_id
            checked_states += 1

            if game.is_game_over() or not _advance(game, rng):
                break

    assert checked_states > 600


def test_determinization_preserves_public_information_and_card_partition():
    game = cs.Game(seed=42)
    reserve = next(
        action
        for action in game.legal_actions
        if action.type == cs.ActionType.RESERVE_DECK
    )
    assert game.apply(reserve, False)
    observer = game.current_player
    before = _game_payload(game)
    public_hash = int(game.board.observable_hash(observer))
    public_features = np.asarray(cs.StateEncoder.encode(game, observer))
    partition = _card_partition(game.board)
    full_hashes = set()

    for seed in range(128):
        world = game.shuffled_clone(observer, seed)
        assert int(world.board.observable_hash(observer)) == public_hash
        np.testing.assert_array_equal(
            cs.StateEncoder.encode(world, observer), public_features
        )
        assert _card_partition(world.board) == partition
        assert world.undo() is False
        full_hashes.add(int(world.board_hash()))

    assert len(full_hashes) > 1
    assert _game_payload(game) == before


def test_invalid_public_game_operations_are_atomic_and_do_not_add_history():
    game = cs.Game(seed=7)
    assert game.apply(game.legal_actions[0], True)
    before = _game_payload(game)
    before_undo = _undo_trace(game)

    invalid_take = cs.Action()
    invalid_take.type = cs.ActionType.TAKE_DIFFERENT
    invalid_take.take = [3, 0, 0, 0, 0]

    invalid_purchase = cs.Action()
    invalid_purchase.type = cs.ActionType.PURCHASE
    invalid_purchase.card_id = int(game.board.visible[0][0])
    invalid_purchase.gold_as = [7, 7, 7, 7, 7]

    operations = [
        lambda: game.apply(cs.Action(), True),
        lambda: game.apply(invalid_take, True),
        lambda: game.apply(invalid_purchase, True),
        lambda: game.apply_action_code((1 << 64) - 1, True),
        lambda: game.apply_legal_action_index(65535, True),
    ]
    for operation in operations:
        assert operation() is False
        assert _game_payload(game) == before
        assert _undo_trace(game) == before_undo

    with pytest.raises(TypeError):
        game.apply(object(), True)
    assert _game_payload(game) == before
    assert _undo_trace(game) == before_undo


@pytest.mark.parametrize(
    ("field", "invalid", "error"),
    [
        ("turn", -1, ValueError),
        ("turn", 65536, ValueError),
        ("current_player", -1, IndexError),
        ("current_player", 2, IndexError),
        ("winner", -3, ValueError),
        ("winner", 2, ValueError),
        ("bank", [4, 4, 4, 4, 4], TypeError),
        ("bank", [4, 4, 4, 4, 4, 256], TypeError),
    ],
)
def test_invalid_scalar_and_fixed_collection_editors_are_atomic(
    field, invalid, error
):
    game = cs.Game(seed=42)
    before = _game_payload(game)
    with pytest.raises(error):
        setattr(game.board, field, invalid)
    assert _game_payload(game) == before


@pytest.mark.parametrize(
    ("field", "invalid"),
    [
        ("gems", [0, 0, 0, 0, 0]),
        ("gems", [0, 0, 0, 0, 0, 256]),
        ("bonuses", [0, 0, 0, 0]),
        ("bonuses", [0, 0, 0, 0, 256]),
        ("reserved", [1, 128]),
        ("reserved_is_hidden", [True, False]),
    ],
)
def test_invalid_player_collection_conversion_preserves_all_fields(field, invalid):
    player = cs.PlayerState()
    player.gems = [1, 2, 3, 0, 1, 2]
    player.bonuses = [2, 1, 0, 3, 1]
    player.reserved = [1, 2, -1]
    player.reserved_is_hidden = [True, False, False]
    before = _player_payload(player)

    with pytest.raises(TypeError):
        setattr(player, field, invalid)
    assert _player_payload(player) == before


def test_invalid_board_player_index_is_atomic():
    game = cs.Game(seed=42)
    before = _game_payload(game)
    replacement = game.board.get_player(0)
    replacement.points = 9
    for index in (-1, 2):
        with pytest.raises(IndexError):
            game.board.set_player(index, replacement)
        assert _game_payload(game) == before


def test_static_catalog_values_are_isolated_copies():
    card = cs.get_card(0)
    noble = cs.get_noble(0)
    card.id = 89
    noble.id = 11
    assert int(cs.get_card(0).id) == 0
    assert int(cs.get_noble(0).id) == 0


def test_member_references_and_value_snapshots_have_safe_python_lifetimes():
    game = cs.Game(seed=42)
    board = game.board
    board_hash = int(board.hash())
    action = game.legal_actions[0]
    action_code = int(action.pack())
    del game
    gc.collect()

    # Game.board uses reference-internal lifetime ownership, while legal
    # actions are detached value snapshots.
    assert int(board.hash()) == board_hash
    assert int(action.pack()) == action_code
    board.turn = 9
    assert int(board.turn) == 9


def test_encoder_numpy_results_own_their_memory_and_are_isolated():
    game = cs.Game(seed=42)
    mask = cs.ActionEncoderV5.get_action_mask(game)
    ids = cs.ActionEncoderV5.legal_action_ids(game)
    mask_v3 = cs.ActionEncoderV3.get_action_mask(game)
    ids_v3 = cs.ActionEncoderV3.legal_action_ids(game)
    arrays = [mask, ids, mask_v3, ids_v3]
    snapshots = [array.copy() for array in arrays]

    assert all(array.flags.owndata for array in arrays)
    for seed in range(64):
        probe = cs.Game(seed=seed)
        cs.ActionEncoderV5.get_action_mask(probe)
        cs.ActionEncoderV5.legal_action_ids(probe)
        cs.ActionEncoderV3.get_action_mask(probe)
    del game
    gc.collect()

    for array, expected in zip(arrays, snapshots):
        np.testing.assert_array_equal(array, expected)

    mask[:] = 0
    fresh = cs.ActionEncoderV5.get_action_mask(cs.Game(seed=42))
    np.testing.assert_array_equal(fresh, snapshots[0])
