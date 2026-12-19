#ifndef CSPLENDOR_SOLVER_REVEAL_ORDER_H
#define CSPLENDOR_SOLVER_REVEAL_ORDER_H

#include "board.h"
#include <algorithm>
#include <array>
#include <vector>

namespace csplendor::solver_internal {

// score must be a pure, action-local function. In particular, reserve return
// colours change after-gems: no cache may be shared with another action.
// Each score is computed once; ties keep ascending card ids.
template <typename Score>
void sort_reveal_cards_by_score(std::vector<int> &cards, Score score) {
  if (cards.size() <= 1)
    return;
  struct ScoredCard {
    int score;
    int card_id;
  };
  // Every production candidate list comes from one FixedStack<40> deck.
  // Retain a checked fallback for larger internal/editor test inputs.
  std::array<ScoredCard, Board::MAX_DECK_SIZE> local;
  std::vector<ScoredCard> overflow;
  ScoredCard *scored = local.data();
  if (cards.size() > local.size()) {
    overflow.resize(cards.size());
    scored = overflow.data();
  }
  for (size_t i = 0; i < cards.size(); ++i)
    scored[i] = {score(cards[i]), cards[i]};
  std::sort(scored, scored + cards.size(),
            [](const ScoredCard &left, const ScoredCard &right) {
              return left.score != right.score ? left.score > right.score
                                                : left.card_id < right.card_id;
            });
  for (size_t i = 0; i < cards.size(); ++i)
    cards[i] = scored[i].card_id;
}

} // namespace csplendor::solver_internal
#endif
