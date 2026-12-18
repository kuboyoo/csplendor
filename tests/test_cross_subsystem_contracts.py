"""Regression contracts spanning domain, rules, encoding and search."""

import csplendor as cs


def test_action_repr_names_noble_and_invalid_actions():
    noble = cs.Action()
    noble.type = cs.ActionType.VISIT_NOBLE
    noble.noble_choice = 3
    assert repr(noble) == "VISIT_NOBLE: N3"
    assert repr(cs.Action()) == "INVALID"
