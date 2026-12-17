from collections import Counter

import pytest

import csplendor as cs

EXCLUDED = {5, 11}
GOLDEN_NOBLES = [[11, 3, 5], [3, 7, 4], [6, 3, 1], [2, 5, 4], [10, 7, 4], [5, 10, 7]]


def _cards(game):
    return game.board.visible, game.board.decks


def test_default_pool_is_all_twelve_nobles():
    for seed in range(50):
        assert cs.Game(seed).serialize_snapshot() == cs.Game(seed, noble_pool=12).serialize_snapshot()
    assert {n for seed in range(200) for n in cs.Game(seed).board.nobles} == set(range(12))


def test_default_deal_of_existing_seeds_is_unchanged():
    # Recorded at 6d0d2e7, before noble_pool existed.
    assert [list(cs.Game(seed).board.nobles) for seed in range(6)] == GOLDEN_NOBLES


def test_pool_of_ten_skips_two_nobles_and_keeps_the_cards():
    same = 0
    for seed in range(2000):
        twelve, ten = cs.Game(seed), cs.Game(seed, noble_pool=10)
        assert _cards(ten) == _cards(twelve)
        kept = [n for n in twelve.board.nobles if n not in EXCLUDED]
        assert len(set(ten.board.nobles)) == 3 and not EXCLUDED & set(ten.board.nobles)
        assert list(ten.board.nobles)[:len(kept)] == kept
        if len(kept) == 3:
            same += 1
            assert ten.serialize_snapshot() == twelve.serialize_snapshot()
    assert 0 < same < 2000


def test_pool_of_ten_deals_every_set_about_equally():
    seeds = 24000
    counts = Counter(frozenset(cs.Game(seed, noble_pool=10).board.nobles) for seed in range(seeds))
    assert len(counts) == 120
    expected = seeds / 120
    chi_square = sum((count - expected) ** 2 / expected for count in counts.values())
    assert chi_square < 190  # 119 degrees of freedom: p is about 4e-5


def test_pool_of_ten_survives_snapshot_clone_and_play():
    game = cs.Game(3, noble_pool=10)
    for step in range(400):
        if game.is_game_over():
            break
        game.apply_random_action(step)
        data = game.serialize_snapshot()
        assert cs.Game.deserialize_snapshot(data).serialize_snapshot() == data
        assert game.clone().serialize_snapshot() == data
        nobles = set(game.board.nobles)
        for player in game.board.players:
            nobles |= set(player.acquired_nobles)
        assert not EXCLUDED & nobles
    assert game.is_game_over()


@pytest.mark.parametrize("pool", [-1, 0, 3, 9, 11, 13])
def test_other_pool_sizes_are_rejected(pool):
    with pytest.raises(ValueError, match="noble_pool"):
        cs.Game(1, noble_pool=pool)
