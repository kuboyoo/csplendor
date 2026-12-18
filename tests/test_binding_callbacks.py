"""Binding ownership contracts."""

from csplendor import Game


def _board_value_signature(board):
    return (
        tuple(tuple(level) for level in board.visible),
        tuple(tuple(level) for level in board.decks),
        tuple(board.nobles),
        tuple(
            (
                int(player.points),
                tuple(player.gems),
                tuple(player.bonuses),
                tuple(player.reserved),
                tuple(player.purchased_cards),
                tuple(player.acquired_nobles),
            )
            for player in board.players
        ),
    )


def test_board_collection_getters_are_independent_value_copies_and_round_trip():
    game = Game(seed=42)
    board = game.board
    player = board.get_player(0)
    player.points = 7
    player.purchased_cards = [1, 2]
    player.acquired_nobles = [0]
    board.set_player(0, player)
    expected_hash = board.hash()
    expected = _board_value_signature(board)

    visible = board.visible
    decks = board.decks
    nobles = board.nobles
    players = board.players
    assert all(isinstance(value, list) for value in (visible, decks, nobles, players))
    assert visible[0] is not board.visible[0]
    assert decks[0] is not board.decks[0]
    assert players[0] is not board.players[0]

    visible[0][0] = -1
    decks[0].clear()
    nobles.clear()
    players[0].points = 0
    assert _board_value_signature(board) == expected
    assert board.hash() == expected_hash

    board.visible = [list(level) for level in expected[0]]
    board.decks = [list(level) for level in expected[1]]
    board.nobles = list(expected[2])
    for index, copied_player in enumerate(board.players):
        board.set_player(index, copied_player)
    assert _board_value_signature(board) == expected
    assert board.hash() == expected_hash
