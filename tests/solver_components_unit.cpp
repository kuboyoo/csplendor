#include "game_snapshot.h"
#include "reveal_solver_components.h"
#include "reveal_verified_solver.h"
#include "solver_action_filter.h"
#include "solver_card_equivalence.h"
#include "solver_line_table.h"
#include "solver_path.h"
#include "solver_reveal_order.h"
#include "solver_search_scratch.h"
#include "solver_tt_types.h"
#include "solver_types.h"
#include "solver_win_threshold.h"
#include "visible_only_solver.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>

namespace {

using csplendor::solver_internal::ActionOrderKey;
using csplendor::solver_internal::CardEquivalenceMask;
using csplendor::solver_internal::ForceStatus;
using csplendor::solver_internal::HiddenOutcomeCatalog;
using csplendor::solver_internal::OracleActionMetadata;
using csplendor::solver_internal::ProofDagBuildAborted;
using csplendor::solver_internal::RecursionPath;
using csplendor::solver_internal::RevealProofDagBuilder;
using csplendor::solver_internal::RevealSearchState;
using csplendor::solver_internal::ScopedPathEntry;
using csplendor::solver_internal::SearchLimit;
using csplendor::solver_internal::SearchLimitExceeded;
using csplendor::solver_internal::StateKeyCore;
using csplendor::solver_internal::ZeroSumScore;

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void test_public_solver_value_contracts() {
  static_assert(std::is_copy_constructible_v<VisibleOnlySolver>);
  static_assert(std::is_copy_assignable_v<VisibleOnlySolver>);
  static_assert(std::is_nothrow_move_constructible_v<VisibleOnlySolver>);
  static_assert(std::is_copy_constructible_v<RevealVerifiedSolver>);
  static_assert(std::is_copy_assignable_v<RevealVerifiedSolver>);
  static_assert(std::is_nothrow_move_constructible_v<RevealVerifiedSolver>);

  VisibleOnlySolver original(1, 1.0);
  VisibleOnlySolver copied = original;
  const auto first = original.solve(Game(1));
  const auto second = copied.solve(Game(1));
  require(first.winner == second.winner &&
              first.unknown_reason == "node limit exceeded" &&
              first.unknown_reason == second.unknown_reason,
          "visible solver copy changed its limit/result contract");

  // Depth 5: the reach cut refutes a depth-3 search from the opening (the
  // attacker cannot reach 15 in two turns) within the node limit.
  RevealVerifiedSolver reveal(0, 5, 500, 0.0, {}, false, 100000, 500000,
                              UINT64_MAX, false, 0, true, true);
  const auto interrupted = reveal.solve(Game(42));
  require(interrupted.unknown_reason == "node limit exceeded",
          "scratch test did not interrupt a recursive search");
  RevealVerifiedSolver reveal_copy = reveal;
  RevealVerifiedSolver assigned(1, 1, 1, 0.0);
  assigned = reveal;
  for (int seed : {43, 42, 44}) {
    const auto reused = reveal.solve(Game(seed));
    const auto copied_result = reveal_copy.solve(Game(seed));
    const auto assigned_result = assigned.solve(Game(seed));
    for (const auto *result : {&copied_result, &assigned_result}) {
      require(result->proven == reused.proven &&
                  result->unknown_reason == reused.unknown_reason &&
                  result->stats.nodes == reused.stats.nodes &&
                  result->stats.legal_moves == reused.stats.legal_moves &&
                  result->stats.memo_hits == reused.stats.memo_hits,
              "reveal copy/reuse after interruption changed search");
    }
  }
}

void test_purchase_visit_diagnostics() {
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
  using csplendor::perf::Counter;
  // An explicit editor fixture keeps this test independent of self-play. The
  // diagnostic belongs to the common enumeration path, including fallback.
  for (int count : {1, 3, 20}) {
    Game game(42);
    game.board.decks[0].count = count;
    auto &player = game.board.players[0];
    player.bonuses = {10, 10, 10, 10, 10};
    player.sync_packed();
    game.board.invalidate_hash();
    Action purchase;
    purchase.type = PURCHASE;
    purchase.card_id = game.board.visible[0][0];
    require(game.is_legal(purchase), "diagnostic fixture purchase is illegal");
    for (size_t edge_limit : {size_t(1), size_t(1000)}) {
      RevealVerifiedSolver solver(0, 3, 0, 0.0, {}, false, 100000, 500000,
                                  purchase.pack(), false, 0, false, true);
      csplendor::perf::reset();
      const auto frontier = solver.split_root(game, edge_limit);
      const auto perf = csplendor::perf::snapshot();
      const auto generated = perf.get(Counter::SolverVisiblePurchaseGenerated);
      const auto visited = perf.get(Counter::SolverVisiblePurchaseVisited);
      require(generated == static_cast<uint64_t>(count), "generated count changed");
      require(visited == std::min(generated, edge_limit + 1), "cutoff visits were miscounted");
      require(perf.get(Counter::SolverVisiblePurchaseRefills) == 1 &&
                  perf.get(Counter::SolverVisiblePurchaseApplyCalls) == visited,
              "purchase scope/apply count changed");
      require(perf.get(Counter::SolverVisiblePurchaseVisited0) == 0 &&
                  perf.get(Counter::SolverVisiblePurchaseVisited1) == (visited == 1) &&
                  perf.get(Counter::SolverVisiblePurchaseVisited2To4) == (visited >= 2 && visited <= 4) &&
                  perf.get(Counter::SolverVisiblePurchaseVisited5Plus) == (visited >= 5),
              "exception/full-enumeration visit histogram changed");
      require(frontier.complete == (edge_limit >= generated), "frontier limit contract changed");
    }
  }
#endif
}

void test_common_search_values() {
  SearchLimit limit(3, 0.0);
  limit.reset();
  limit.check(2);
  bool threw = false;
  try {
    limit.check(3);
  } catch (const SearchLimitExceeded &exc) {
    threw = std::string(exc.what()) == "node limit exceeded";
  }
  require(threw, "node limit boundary or error text changed");

  const StateKeyCore left{123, 1, 2, 3, 4, true, 0};
  const StateKeyCore same{123, 1, 2, 3, 4, true, 0};
  const StateKeyCore other{123, 1, 2, 3, 5, true, 0};
  require(left == same && !(left == other),
          "shared state-key equality is inconsistent");
  require(ZeroSumScore::from_winner(0) == 1 &&
              ZeroSumScore::from_winner(1) == -1 &&
              ZeroSumScore::winner(0) == -2,
          "shared solver score/tie mapping changed");

  const ActionOrderKey purchase{0, -3, 9};
  const ActionOrderKey take{2, 0, 1};
  require(purchase < take, "shared action ordering changed");
}

void test_reveal_score_order_and_locality() {
  using csplendor::solver_internal::sort_reveal_cards_by_score;
  // Cover the 40-card production bound, larger fallback, all ties, negative
  // values and integer extremes without subtraction-based comparisons.
  for (int size : {0, 1, 2, 16, 40, 41, 90}) {
    for (int action = 0; action < 6; ++action) {
      std::vector<int> cards;
      for (int i = 0; i < size; ++i)
        cards.push_back(size - i - 1);
      const auto score = [action](int card) {
        if (action == 0)
          return 0;
        if (action == 1)
          return card % 2 ? std::numeric_limits<int>::min()
                          : std::numeric_limits<int>::max();
        return (card * 7 + action * card) % 11 - 5;
      };
      auto expected = cards;
      sort_reveal_cards_by_score<false>(expected, score);
      size_t calls = 0;
      sort_reveal_cards_by_score<true>(cards, [&](int card) {
        ++calls;
        return score(card);
      });
      require(cards == expected, "cached reveal order differs from comparator");
#ifndef CSPLENDOR_VERIFY_REVEAL_SCORE_ORDER
      require(calls == (size > 1 ? static_cast<size_t>(size) : 0),
              "reveal score must be computed once per candidate, not per compare");
#endif
    }
  }
  std::vector<int> cards{3, 2, 1, 0};
  const auto original = cards;
  bool threw = false;
  try {
    sort_reveal_cards_by_score<true>(cards, [](int) -> int {
      throw std::runtime_error("score failure");
    });
  } catch (const std::runtime_error &) {
    threw = true;
  }
  require(threw && cards == original, "score exception was swallowed or mutated input");
}

void test_defender_reserve_order_depends_on_return_colour() {
  for (bool simple : {false, true}) {
    Game game(42);
    game.simple_payment_mode = simple;
    Board &board = game.board.begin_editor_mutation();
    board.players[0].gems = {2, 2, 2, 2, 2, 0};
    board.players[0].sync_packed();
    board.bank = {2, 2, 2, 2, 2, 5};
    const auto input_hash = board.hash();
    RevealVerifiedSolver solver(1, 3, 0, 0.0, {}, false, 100000, 500000,
                                UINT64_MAX, false, 0, true, true);
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
    csplendor::perf::reset();
#endif
    const auto result = solver.split_root(game, 50000);
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
    const auto counts = csplendor::perf::snapshot();
    const auto score_calls = counts.get(
        csplendor::perf::Counter::SolverDefenderReserveScoreCalls);
    const auto candidates = counts.get(
        csplendor::perf::Counter::SolverDefenderReserveSortCandidates);
    require(candidates > 0, "defender reserve score path was not exercised");
#ifndef CSPLENDOR_VERIFY_REVEAL_SCORE_ORDER
    require(csplendor::solver_internal::cache_reveal_scores_enabled
                ? score_calls == candidates
                : score_calls > candidates,
            "defender reserve score-call mechanism changed");
#endif
    std::cout << "defender reserve simple=" << simple
              << " score_calls=" << score_calls
              << " candidates=" << candidates << '\n';
#endif
    require(result.complete, "defender reserve frontier was not complete");
    std::unordered_map<uint64_t, std::pair<int, int>> last;
    std::set<int> return_colours;
    for (const auto &edge : result.edges) {
      const Action action = Action::unpack(edge.action_code);
      if (action.type != RESERVE_DECK)
        continue;
      const Card &card = get_card(edge.reveal_card);
      int shortage = 0;
      for (int colour = 0; colour < 5; ++colour) {
        const int available = 2 - action.return_gems[colour];
        shortage += std::max(0, static_cast<int>(card.cost[colour]) - available);
      }
      const int gold = 1 - action.return_gems[GOLD];
      const int gap = std::max(0, shortage - gold);
      // This fixture has zero bonuses/points; no card can win or earn a noble.
      const int score = (gap == 0 ? 100000 : 0) + card.points * 10000 -
                        gap * 100 + card.bonus;
      const std::pair<int, int> order{-score, edge.reveal_card};
      const auto previous = last.find(edge.action_code);
      require(previous == last.end() || previous->second <= order,
              "defender reserve reused another action's score/order");
      last[edge.action_code] = order;
      for (int colour = 0; colour < 6; ++colour)
        if (action.return_gems[colour])
          return_colours.insert(colour);
    }
    // Deck reservations carry no return: one action per level, and the
    // excess token is returned by a following RETURN_GEM decision.
    require(last.size() == 3 && return_colours.empty(),
            "defender reserve oracle did not cover every level");
    require(game.board.hash() == input_hash && game.simple_payment_mode == simple,
            "sorting a frontier mutated its input game");
  }
}

void test_solver_tt_layout_and_value_contracts() {
  using namespace csplendor::solver_internal;
  const StateKeyCore core{123, 1, 2, 3, 4, true, 0};
  const RevealStateKey key(core, 5, 6, 7, 8, 2, 3);
  const RevealStateKey same(core, 5, 6, 7, 8, 2, 3);
  require(key == same &&
              RevealStateKeyHash{}(key) == RevealStateKeyHash{}(same),
          "reveal TT key equality/hash contract changed");
  require(key != RevealStateKey(core, 9, 6, 7, 8, 2, 3) &&
              key != RevealStateKey(core, 5, 9, 7, 8, 2, 3) &&
              key != RevealStateKey(core, 5, 6, 9, 8, 2, 3) &&
              key != RevealStateKey(core, 5, 6, 7, 9, 2, 3) &&
              key != RevealStateKey(core, 5, 6, 7, 8, 4, 3) &&
              key != RevealStateKey(core, 5, 6, 7, 8, 2, 4),
          "reveal TT key omitted a semantic field");
  require(key != RevealStateKey(StateKeyCore{124, 1, 2, 3, 4, true, 0}, 5, 6, 7,
                                8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 2, 2, 3, 4, true, 0}, 5,
                                    6, 7, 8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 1, 3, 3, 4, true, 0}, 5,
                                    6, 7, 8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 1, 2, 4, 4, true, 0}, 5,
                                    6, 7, 8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 1, 2, 3, 5, true, 0}, 5,
                                    6, 7, 8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 1, 2, 3, 4, false, 0}, 5,
                                    6, 7, 8, 2, 3) &&
              key != RevealStateKey(StateKeyCore{123, 1, 2, 3, 4, true, 1}, 5,
                                    6, 7, 8, 2, 3),
          "reveal TT packed metadata omitted a core field");

  const RevealStateKey default_key;
  const RevealStateKey constructed_default(StateKeyCore{}, 0, 0, 0, 0, 0, 0);
  require(default_key == constructed_default,
          "reveal TT default key differs from its logical default state");

  const RevealStateKey exact_source(core, 5, 6, 0, 0, 2, 3);
  const RevealExactDepthStateKey exact_key(exact_source, 7);
  const RevealExactDepthStateKey exact_same(exact_source, 7);
  require(exact_key == exact_same &&
              RevealExactDepthStateKeyHash{}(exact_key) ==
                  RevealExactDepthStateKeyHash{}(exact_same),
          "exact reveal TT key equality/hash contract changed");
  require(RevealExactStateKey{} == RevealExactStateKey(constructed_default),
          "exact reveal TT default key differs from its logical default state");
  bool rejected_non_root_independent = false;
  try {
    (void)RevealExactStateKey(key);
  } catch (const std::invalid_argument &) {
    rejected_non_root_independent = true;
  }
  require(rejected_non_root_independent,
          "exact reveal TT key accepted acquired-hidden state");
  // The depth is part of the key: different depths are different keys, a
  // default key has none (an empty table slot), and a depth of 255 does not
  // fit the metadata word.
  require(exact_key.depth() == 7 && !exact_key.empty() &&
              RevealExactDepthStateKey{}.empty() &&
              RevealDepthStateKey{}.empty() &&
              !(exact_key == RevealExactDepthStateKey(exact_source, 8)) &&
              !(RevealDepthStateKey(key, 3) == RevealDepthStateKey(key, 4)) &&
              RevealDepthStateKey(key, 3).depth() == 3 &&
              RevealDepthStateKey(key, 0).state.board_hash() == key.board_hash(),
          "reveal TT depth key lost its depth or empty marker");
  bool rejected_depth = false;
  try {
    (void)RevealDepthStateKey(key, 255);
  } catch (const std::out_of_range &) {
    rejected_depth = true;
  }
  require(rejected_depth, "reveal TT depth key accepted a depth of 255");

  RevealMemoEntry transient(ForceStatus::PROVEN, 42, 17, true, 70000, false);
  require(transient.status() == ForceStatus::PROVEN &&
              transient.action_code() == 42 && transient.reveal_card() == 17 &&
              transient.has_action() && transient.action_count() == 70000 &&
              !transient.replayable(),
          "transient reveal TT entry lost a field");
  transient.set_status(ForceStatus::REFUTED);
  transient.set_action_count(70001);
  require(transient.status() == ForceStatus::REFUTED &&
              transient.action_count() == 70001 &&
              !transient.action_count_deferred(),
          "transient reveal TT entry update changed semantics");
  transient.defer_action_count();
  require(transient.action_count_deferred() && transient.action_count() == 0 &&
              transient.status() == ForceStatus::REFUTED &&
              transient.has_action() && !transient.replayable(),
          "deferring the action count disturbed the other entry fields");

  RevealPersistentEntry persistent(ForceStatus::PROVEN, 84, CARD_COUNT - 1,
                                   true, MAX_MOVES, true);
  const RevealPersistentEntry non_replayable(ForceStatus::REFUTED, 85, -1, true,
                                             MAX_MOVES, false);
  persistent.set_generation(UINT64_MAX - 1);
  persistent.set_last_touched(UINT64_MAX);
  require(persistent.status() == ForceStatus::PROVEN &&
              persistent.action_code() == 84 &&
              persistent.reveal_card() == CARD_COUNT - 1 &&
              persistent.has_action() &&
              persistent.action_count() == MAX_MOVES &&
              !persistent.action_count_deferred() &&
              persistent.replayable() && !non_replayable.replayable() &&
              persistent.generation() == UINT64_MAX - 1 &&
              persistent.last_touched() == UINT64_MAX,
          "persistent reveal TT entry lost a field or counter width");
  persistent.defer_action_count();
  require(persistent.action_count_deferred() && persistent.action_count() == 0 &&
              persistent.generation() == UINT64_MAX - 1,
          "deferring the persistent action count disturbed the other fields");

  VisibleMemoEntry visible(1, VisibleMemoEntry::Bound::LOWER,
#ifdef CSPLENDOR_COMPACT_SOLVER_REASONS
                           VisibleEntryReason::CurrentPlayerWin,
#else
                           std::string(
                               "current_player_can_force_visible_only_win"),
#endif
                           126, true, MAX_MOVES);
  VisibleForceEntry forced(ForceStatus::REFUTED, 168, true, MAX_MOVES);
  require(visible.score() == 1 &&
              visible.bound() == VisibleMemoEntry::Bound::LOWER &&
              visible.action_code() == 126 && visible.has_action() &&
              visible.action_count() == MAX_MOVES &&
              forced.status() == ForceStatus::REFUTED &&
              forced.action_code() == 168 && forced.has_action() &&
              forced.action_count() == MAX_MOVES,
          "visible TT compact entry lost a field");

#ifdef CSPLENDOR_COMPACT_SOLVER_TT_ENTRIES
  bool rejected_visible_count = false;
  try {
    (void)VisibleForceEntry(
        ForceStatus::PROVEN, 0, false,
        static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1);
  } catch (const std::overflow_error &) {
    rejected_visible_count = true;
  }
  require(rejected_visible_count,
          "compact visible TT accepted an overflowing action count");
#endif
  if constexpr (sizeof(size_t) > sizeof(uint32_t)) {
    bool rejected_persistent_count = false;
    try {
      (void)RevealPersistentEntry(
          ForceStatus::PROVEN, 0, -1, false,
          static_cast<size_t>(std::numeric_limits<uint32_t>::max()) + 1, true);
    } catch (const std::overflow_error &) {
      rejected_persistent_count = true;
    }
    require(rejected_persistent_count,
            "compact persistent TT accepted an overflowing action count");
  }

  const SolverTtLayoutMetrics layout = solver_tt_layout_metrics();
  require(layout.reveal_exact_state_key < layout.reveal_state_key &&
              layout.reveal_exact_depth_key < layout.reveal_depth_key &&
              layout.reveal_memo_entry < layout.reveal_persistent_entry &&
              layout.visible_force_entry < layout.reveal_persistent_entry &&
              layout.visible_force_bounds < 2 * layout.reveal_persistent_entry,
          "compact solver TT did not retain its portable size relationships");
  // The depth travels inside the key, so the depth keys are as large as the
  // state keys, and one table slot (key + entry) is one 64-byte cache line.
  require(layout.reveal_state_key == 48 && layout.reveal_depth_key == 48 &&
              layout.reveal_exact_state_key == 32 &&
              layout.reveal_exact_depth_key == 32 &&
              layout.reveal_memo_entry == 16 &&
              layout.reveal_persistent_entry == 32 &&
              layout.reveal_memo_value == 64 &&
              layout.reveal_persistent_value == 64,
          "reveal TT layout exceeded its one-cache-line slot budget");
#if defined(__GLIBCXX__)
  if constexpr (sizeof(void *) == 8) {
    require(layout.reveal_proof_node_value == 56 &&
                layout.visible_force_entry == 16 &&
                layout.visible_force_bounds == 40 &&
                layout.visible_force_value == 40 &&
                layout.visible_bounds_value == 56,
            "compact solver TT layout exceeded its 64-bit libstdc++ budget");
#ifdef CSPLENDOR_COMPACT_SOLVER_REASONS
    require(layout.visible_memo_entry == 16 && layout.visible_memo_value == 32,
            "compact visible minimax TT layout exceeded its 64-bit libstdc++ "
            "budget");
#else
    require(layout.visible_memo_entry == 56 && layout.visible_memo_value == 72,
            "string-reason visible minimax TT 64-bit libstdc++ baseline "
            "changed");
#endif
  }
#endif
}

void test_solver_tt_full_key_collision_contract() {
  using namespace csplendor::solver_internal;
  struct ConstantHash {
    size_t operator()(const RevealDepthStateKey &) const noexcept { return 0; }
  };

  std::unordered_map<RevealDepthStateKey, int, ConstantHash> table;
  table.reserve(128);
  for (int index = 0; index < 128; ++index) {
    const StateKeyCore core{static_cast<uint64_t>(1000 + index),
                            static_cast<uint8_t>(index % 16),
                            static_cast<uint8_t>((index + 1) % 16),
                            static_cast<uint8_t>(index % 32),
                            static_cast<uint8_t>((index + 3) % 32),
                            (index & 1) != 0,
                            static_cast<int8_t>((index % 3) - 1)};
    const RevealStateKey state(
        core, static_cast<uint64_t>(index), static_cast<uint64_t>(index) << 1,
        static_cast<uint64_t>(index) << 2, static_cast<uint64_t>(index) << 3,
        static_cast<uint8_t>(index % 4), static_cast<uint8_t>((index + 1) % 4));
    table.emplace(RevealDepthStateKey{state, index % 9}, index);
  }
  require(table.size() == 128,
          "solver TT collapsed distinct keys under hash collision");

  for (int index = 0; index < 128; ++index) {
    const StateKeyCore core{static_cast<uint64_t>(1000 + index),
                            static_cast<uint8_t>(index % 16),
                            static_cast<uint8_t>((index + 1) % 16),
                            static_cast<uint8_t>(index % 32),
                            static_cast<uint8_t>((index + 3) % 32),
                            (index & 1) != 0,
                            static_cast<int8_t>((index % 3) - 1)};
    const RevealStateKey state(
        core, static_cast<uint64_t>(index), static_cast<uint64_t>(index) << 1,
        static_cast<uint64_t>(index) << 2, static_cast<uint64_t>(index) << 3,
        static_cast<uint8_t>(index % 4), static_cast<uint8_t>((index + 1) % 4));
    const RevealDepthStateKey key{state, index % 9};
    const auto found = table.find(key);
    require(found != table.end() && found->second == index,
            "solver TT failed a full-key lookup under hash collision");
  }

  const RevealStateKey duplicate_state(StateKeyCore{1007, 7, 8, 7, 10, true, 0},
                                       7, 14, 28, 56, 3, 0);
  const RevealDepthStateKey duplicate{duplicate_state, 7};
  table[duplicate] = 999;
  require(table.size() == 128 && table.at(duplicate) == 999,
          "solver TT collision update duplicated an existing key");
}

// The open-addressing table (src/solver_flat_table.h): finds what it stores,
// overwrites in place, grows past its first capacity, erases by predicate
// with intact probe chains, respects the entry limit's capacity, and clears.
void test_flat_memo_table_contract() {
  using namespace csplendor::solver_internal;
  struct ConstantHash {
    size_t operator()(const RevealDepthStateKey &) const noexcept { return 7; }
  };
  using Table = FlatMemoTable<RevealDepthStateKey, RevealMemoEntry, ConstantHash>;
  static_assert(sizeof(Table::Slot) == 64, "flat table slot must be 64 bytes");
  const auto make_key = [](int index) {
    const StateKeyCore core{static_cast<uint64_t>(1000 + index),
                            static_cast<uint8_t>(index % 16),
                            static_cast<uint8_t>((index + 1) % 16),
                            static_cast<uint8_t>(index % 32),
                            static_cast<uint8_t>((index + 3) % 32),
                            (index & 1) != 0,
                            static_cast<int8_t>((index % 3) - 1)};
    const RevealStateKey state(
        core, static_cast<uint64_t>(index), static_cast<uint64_t>(index) << 1,
        static_cast<uint64_t>(index) << 2, static_cast<uint64_t>(index) << 3,
        static_cast<uint8_t>(index % 4), static_cast<uint8_t>((index + 1) % 4));
    return RevealDepthStateKey{state, index % 9};
  };

  Table table;
  require(table.empty() && table.capacity() == 0 &&
              table.find(make_key(0)) == nullptr,
          "flat table did not start empty without allocating");
  // Every key hashes to the same home: a worst-case probe chain, over more
  // entries than MIN_CAPACITY so the table rehashes while probing.
  const int count = 1500;
  for (int index = 0; index < count; ++index)
    table.insert(make_key(index),
                 RevealMemoEntry(ForceStatus::PROVEN, index, -1, true, index));
  require(table.size() == static_cast<size_t>(count) &&
              table.capacity() * Table::LOAD_NUM >= table.size() * Table::LOAD_DEN,
          "flat table lost entries or exceeded its load factor while growing");
  for (int index = 0; index < count; ++index) {
    const RevealMemoEntry *entry = table.find(make_key(index));
    require(entry != nullptr && entry->action_code() == static_cast<uint64_t>(index),
            "flat table failed a lookup under hash collision");
  }
  require(table.find(make_key(count)) == nullptr,
          "flat table found a key that was never inserted");

  *table.find(make_key(5)) = RevealMemoEntry(ForceStatus::REFUTED, 999, -1, true, 1);
  require(table.size() == static_cast<size_t>(count) &&
              table.find(make_key(5))->action_code() == 999,
          "flat table overwrite changed the size or the entry");

  // Erase the odd codes: the even ones stay reachable through the shifted
  // chains, and a predicate that erases a bounded number stops at the bound.
  table.erase_if([](const RevealDepthStateKey &, const RevealMemoEntry &entry) {
    return entry.action_code() % 2 == 1;
  });
  require(table.size() == static_cast<size_t>(count / 2),
          "flat table erase_if removed the wrong number of entries");
  for (int index = 0; index < count; ++index) {
    const RevealMemoEntry *entry = table.find(make_key(index));
    const bool expected_present = index % 2 == 0 && index != 5;
    require((entry != nullptr) == expected_present,
            "flat table lookup after erase_if disagrees with the predicate");
  }
  size_t budget = 3;
  table.erase_if([&](const RevealDepthStateKey &, const RevealMemoEntry &) {
    if (budget == 0)
      return false;
    --budget;
    return true;
  });
  require(table.size() == static_cast<size_t>(count / 2 - 3),
          "flat table erase_if ignored a stateful predicate");
  size_t visited = 0;
  table.for_each([&](const RevealDepthStateKey &key, const RevealMemoEntry &) {
    visited += !key.empty();
  });
  require(visited == table.size(), "flat table for_each skipped live entries");

  const size_t capacity_before = table.capacity();
  table.clear();
  require(table.empty() && table.capacity() == capacity_before &&
              table.find(make_key(0)) == nullptr,
          "flat table clear did not empty the table in place");

  // With an entry limit the capacity grows along C >> k (k >= 3) and then
  // jumps to C = capacity_for(limit), never beyond: the limit's entries fit
  // without a rehash, the memory is bounded by limit * 64 / 0.7 bytes, and the
  // rehash that copies a large table starts from at most C / 8.
  Table limited;
  limited.set_entry_limit(20000);
  require(Table::capacity_for(20000) == 28572,
          "flat table capacity_for(20000) is not ceil(20000 / 0.7)");
  std::vector<size_t> capacities;
  for (int index = 0; index < 20000; ++index) {
    const StateKeyCore core{static_cast<uint64_t>(index), 0, 0, 0, 0, false, 0};
    limited.insert(RevealDepthStateKey{RevealStateKey(core, 0, 0, 0, 0, 0, 0), 1},
                   RevealMemoEntry());
    if (capacities.empty() || limited.capacity() != capacities.back())
      capacities.push_back(limited.capacity());
  }
  require(limited.size() == 20000 && limited.capacity() == 28572 &&
              capacities == std::vector<size_t>{1785, 3571, 28572} &&
              limited.memory_bytes() == 28572 * 64,
          "flat table did not grow 1785 -> 3571 -> 28572 for a limit of 20000");
  Table unlimited;
  for (int index = 0; index < 1500; ++index)
    unlimited.insert(make_key(index), RevealMemoEntry());
  require(unlimited.capacity() == 4096,
          "unlimited flat table did not double from MIN_CAPACITY");
}

void test_line_table_is_bounded() {
  using csplendor::solver_internal::LineTable;
  LineTable table;
  table.set_max_slots(LineTable::MIN_SLOTS * 2);
  require(table.find(1) == nullptr && table.capacity() == 0,
          "line table did not start empty without allocating");
  // Below the cap the table holds every entry (doubling at load 0.5).
  const uint64_t below = LineTable::MIN_SLOTS / 2 + 10;
  for (uint64_t key = 1; key <= below; ++key)
    table.put(key * 0x9E3779B97F4A7C15ull, key);
  require(table.capacity() == LineTable::MIN_SLOTS * 2 && table.size() == below,
          "line table did not double below its cap");
  for (uint64_t key = 1; key <= below; ++key) {
    const auto *slot = table.find(key * 0x9E3779B97F4A7C15ull);
    require(slot != nullptr && slot->code == key, "line table lost an entry below its cap");
  }
  table.put(0x9E3779B97F4A7C15ull, 777);
  require(table.size() == below && table.find(0x9E3779B97F4A7C15ull)->code == 777,
          "line table put did not update an existing key");
  // At the cap it never grows: new keys overwrite, the newest is found.
  for (uint64_t key = 1; key <= LineTable::MIN_SLOTS * 4; ++key) {
    const uint64_t hashed = (key + 1'000'000) * 0xD6E8FEB86659FD93ull;
    table.put(hashed, key);
    const auto *slot = table.find(hashed);
    require(slot != nullptr && slot->code == key, "line table lost the newest entry at its cap");
  }
  require(table.capacity() == LineTable::MIN_SLOTS * 2 &&
              table.size() <= table.capacity(),
          "line table grew past its cap");
  table.clear();
  require(table.size() == 0 && table.find(0x9E3779B97F4A7C15ull) == nullptr,
          "line table clear left entries");
  // Key 0 marks a free slot; it is stored as key 1.
  table.put(0, 5);
  require(table.find(1) != nullptr && table.find(1)->code == 5,
          "line table did not map key 0 to key 1");
}

void test_recursive_path_lifo_guard() {
  using Path = RecursionPath<int, std::hash<int>>;
  Path path(4);
  const int first_key = 7;
  const int second_key = 9;
  require(path.empty() && path.size() == 0 && !path.contains(7),
          "recursive path did not start empty");
  {
    ScopedPathEntry<Path> first(path, first_key);
    require(!path.empty() && path.size() == 1 && path.contains(7) &&
                !path.contains(9),
            "recursive path did not retain its first frame");
    {
      ScopedPathEntry<Path> second(path, second_key);
      require(path.size() == 2 && path.contains(7) && path.contains(9),
              "recursive path lost a nested frame");
    }
    require(path.size() == 1 && path.contains(7) && !path.contains(9),
            "recursive path guard did not pop the nested frame");
  }
  require(path.empty() && !path.contains(7),
          "recursive path guard did not pop the root frame");

  Path unbounded_path(4, false);
  {
    ScopedPathEntry<Path> entry(unbounded_path, first_key);
    require(unbounded_path.contains(first_key),
            "unbounded recursive path did not retain its hash entry");
  }
  require(unbounded_path.empty(),
          "unbounded recursive path guard did not erase its hash entry");
}

void test_card_equivalence_classes_match_tuple_oracle() {
  const auto &classes = csplendor::solver_internal::CARD_EQUIVALENCE_CLASSES;
  require(classes.class_count > 0 && classes.class_count <= 128,
          "card equivalence class count does not fit its mask");
  for (int left = 0; left < CARD_COUNT; ++left) {
    for (int right = 0; right < CARD_COUNT; ++right) {
      const bool same_class =
          classes.class_ids[left] == classes.class_ids[right];
      const bool same_tuple =
          csplendor::solver_internal::same_card_equivalence_tuple(
              get_card(left), get_card(right));
      require(same_class == same_tuple,
              "card equivalence class and tuple oracle disagree");
    }
  }

  CardEquivalenceMask mask;
  const uint8_t first = classes.class_ids[0];
  require(mask.insert(first) && !mask.insert(first),
          "card equivalence mask did not reject a duplicate class");
}

ActionOrderKey ordered_test_action(Action action, int rank, int neg_points) {
  return ActionOrderKey{rank, neg_points, action.pack()};
}

void test_compact_forced_action_filter_order_and_caps() {
  std::vector<ActionOrderKey> actions;
  Action purchase;
  purchase.type = PURCHASE;
  purchase.card_id = 4;
  actions.push_back(ordered_test_action(purchase, 0, -1));
  for (int card = 9; card >= 0; --card) {
    Action reserve;
    reserve.type = RESERVE_VISIBLE;
    reserve.card_id = static_cast<int8_t>(card);
    actions.push_back(ordered_test_action(reserve, 1, 0));
  }
  for (int score = 0; score < 10; ++score) {
    Action take;
    take.type = TAKE_DIFFERENT;
    take.take[score % 5] = 1;
    take.return_gems[(score + 1) % 5] = static_cast<uint8_t>(score / 5);
    actions.push_back(ordered_test_action(take, 2, 0));
  }
  Action pass;
  pass.type = PASS;
  actions.push_back(ordered_test_action(pass, 9, 0));

  const auto filtered =
      csplendor::solver_internal::compact_forced_attacker_actions<6, 3>(
          actions, [](const Action &action) {
            return static_cast<int>(action.return_gems[0]) * 10 +
                   static_cast<int>(action.take[0]);
          });
  require(filtered.size() == 11,
          "compact forced-action filter did not enforce category caps");
  require(Action::unpack(filtered.front().code).type == PURCHASE,
          "compact forced-action filter moved purchases out of first place");
  for (size_t index = 1; index < 7; ++index)
    require(Action::unpack(filtered[index].code).type == TAKE_DIFFERENT,
            "compact forced-action filter did not group selected takes");
  for (size_t index = 7; index < 10; ++index)
    require(Action::unpack(filtered[index].code).type == RESERVE_VISIBLE,
            "compact forced-action filter did not group selected reserves");
  require(Action::unpack(filtered.back().code).type == PASS,
          "compact forced-action filter did not preserve passthrough tail");
  require(filtered[7].code < filtered[8].code &&
              filtered[8].code < filtered[9].code,
          "compact forced-action filter did not order reserves");

  const auto score = [](const Action &action) {
    return static_cast<int>(action.return_gems[0]) * 10 +
           static_cast<int>(action.take[0]);
  };
  Action noble;
  noble.type = VISIT_NOBLE;
  actions.push_back(ordered_test_action(noble, 0, -3));
  Action same;
  same.type = TAKE_SAME;
  same.take[2] = 2;
  actions.push_back(ordered_test_action(same, 2, 0));
  // Independent main-style oracle: sort entire categories, rotate the hint,
  // then truncate. Include every hint (inside/outside caps), missing hints,
  // short categories, empty input, and different input permutations.
  for (int permutation = 0; permutation < 3; ++permutation) {
    std::rotate(actions.begin(), actions.begin() + 1, actions.end());
    if (permutation == 2)
      std::reverse(actions.begin(), actions.end());
    for (size_t count = 0; count <= actions.size(); ++count) {
      const std::vector<ActionOrderKey> input(actions.begin(),
                                              actions.begin() + count);
      for (size_t hint_index = 0; hint_index <= actions.size(); ++hint_index) {
        const uint64_t hint = hint_index == actions.size()
                                  ? UINT64_MAX : actions[hint_index].code;
        std::vector<ActionOrderKey> purchases, takes, reserves, other;
        for (const auto &ordered : input) {
          const auto type = Action::unpack(ordered.code).type;
          if (type == PURCHASE || type == VISIT_NOBLE)
            purchases.push_back(ordered);
          else if (type == TAKE_DIFFERENT || type == TAKE_SAME)
            takes.push_back(ordered);
          else if (type == RESERVE_VISIBLE)
            reserves.push_back(ordered);
          else
            other.push_back(ordered);
        }
        std::sort(takes.begin(), takes.end(), [&](const auto &left,
                                                const auto &right) {
          const int ls = score(Action::unpack(left.code));
          const int rs = score(Action::unpack(right.code));
          return ls == rs ? left < right : ls > rs;
        });
        std::sort(reserves.begin(), reserves.end());
        auto expected_no_hint = purchases;
        expected_no_hint.insert(expected_no_hint.end(), takes.begin(),
                                takes.begin() + std::min<size_t>(6, takes.size()));
        expected_no_hint.insert(expected_no_hint.end(), reserves.begin(),
                                reserves.begin() + std::min<size_t>(3, reserves.size()));
        expected_no_hint.insert(expected_no_hint.end(), other.begin(), other.end());
        const auto actual_no_hint =
            csplendor::solver_internal::compact_forced_attacker_actions<6, 3, false>(
                input, score, hint);
        require(actual_no_hint.size() == expected_no_hint.size(), "no-hint category caps changed");
        for (size_t i = 0; i < expected_no_hint.size(); ++i)
          require(actual_no_hint[i].code == expected_no_hint[i].code &&
                      actual_no_hint[i].rank == expected_no_hint[i].rank &&
                      actual_no_hint[i].neg_points == expected_no_hint[i].neg_points,
                  "no-hint filter differs from full sort oracle");
        for (auto *category : {&takes, &reserves}) {
          const auto found = std::find_if(
              category->begin(), category->end(),
              [hint](const auto &item) { return item.code == hint; });
          if (found != category->end())
            std::rotate(category->begin(), found, found + 1);
        }
        takes.resize(std::min<size_t>(6, takes.size()));
        reserves.resize(std::min<size_t>(3, reserves.size()));
        auto expected = purchases;
        for (const auto *category : {&takes, &reserves, &other})
          expected.insert(expected.end(), category->begin(), category->end());
        const auto actual =
            csplendor::solver_internal::compact_forced_attacker_actions<6, 3, true>(
                input, score, hint);
        require(actual.size() == expected.size(), "hint changed category caps");
        for (size_t i = 0; i < expected.size(); ++i)
          require(actual[i].code == expected[i].code &&
                      actual[i].rank == expected[i].rank &&
                      actual[i].neg_points == expected[i].neg_points,
                  "hint filter differs from main oracle");
      }
    }
  }
}

void test_hidden_and_oracle_components() {
  Game game(0);
  HiddenOutcomeCatalog catalog;
  catalog.remember_initial_position(game);
  const int visible = game.board.visible[0][0];
  const int hidden = game.board.decks[0][0];
  require(catalog.is_initially_known(visible) &&
              catalog.is_initially_hidden(hidden),
          "initial visible/hidden card classification changed");
  require(HiddenOutcomeCatalog::is_claimed(game.board, visible) &&
              !HiddenOutcomeCatalog::is_claimed(game.board, hidden),
          "hidden-card claim detection changed");
  const auto unseen = catalog.unseen_cards(game.board);
  require(unseen.contains(hidden), "unseen-card state key omitted a deck card");

  OracleActionMetadata ordinary;
  OracleActionMetadata purchase;
  purchase.oracle_card = hidden;
  require(!ordinary.is_oracle() && purchase.is_oracle() &&
              ordinary.less_than(purchase),
          "oracle metadata classification/order changed");
}

void test_incremental_reveal_search_state_and_fallback() {
  Game game(20260905);
  HiddenOutcomeCatalog catalog;
  catalog.remember_initial_position(game);
  RevealSearchState state;
  const bool initialized = state.initialize(game, catalog);
  if (csplendor::solver_internal::config::
          incremental_reveal_search_state_enabled) {
    require(initialized && state.active() &&
                state.matches_reference(game.board, catalog),
            "canonical reveal sidecar did not select the fast path");
  } else {
    require(!initialized && !state.active(),
            "disabled reveal sidecar unexpectedly selected the fast path");
  }

  if (state.active()) {
    // Exercise ordinary transitions (including concrete visible refills) and
    // compare every incremental component with the scan oracle.
    for (int ply = 0; ply < 40 && !game.is_game_over(); ++ply) {
      const auto codes = game.legal_action_codes();
      require(!codes.empty(), "reveal sidecar trajectory ran out of actions");
      auto selected = codes.begin();
      for (auto it = codes.begin(); it != codes.end(); ++it) {
        const Action action = Action::unpack(*it);
        if (action.type == PURCHASE || action.type == VISIT_NOBLE) {
          selected = it;
          break;
        }
      }
      const auto before = state.observe_before(game.board);
      require(game.apply_action_code_trusted(*selected, false),
              "reveal sidecar trajectory transition failed");
      state.observe_after(before, game.board, catalog);
      require(state.active() && state.matches_reference(game.board, catalog),
              "reveal sidecar diverged after an ordinary transition");
    }

    // An exact deck-reserve outcome removes an arbitrary card while retaining
    // the legacy erase order of every other card.
    Game reserve_game(99);
    HiddenOutcomeCatalog reserve_catalog;
    reserve_catalog.remember_initial_position(reserve_game);
    RevealSearchState reserve_state;
    require(reserve_state.initialize(reserve_game, reserve_catalog),
            "deck-reserve sidecar initialization failed");
    const int level = 0;
    int selected_card = reserve_game.board.decks[level][0];
    int selected_cost = 1000;
    for (uint8_t candidate_id : reserve_game.board.decks[level]) {
      const Card &candidate = get_card(candidate_id);
      int cost = 0;
      for (uint8_t amount : candidate.cost)
        cost += amount;
      if (cost < selected_cost) {
        selected_card = candidate_id;
        selected_cost = cost;
      }
    }
    std::vector<uint8_t> expected_deck(reserve_game.board.decks[level].begin(),
                                       reserve_game.board.decks[level].end());
    expected_deck.erase(std::find(expected_deck.begin(), expected_deck.end(),
                                  static_cast<uint8_t>(selected_card)));
    require(reserve_state.move_deck_card_to_back(reserve_game.board, level,
                                                 selected_card),
            "exact reveal card could not be moved to the pop position");
    const auto before = reserve_state.observe_before(reserve_game.board);
    Action reserve;
    reserve.type = RESERVE_DECK;
    reserve.deck_level = level;
    require(reserve_game.apply_trusted(reserve, false),
            "exact deck-reserve transition failed");
    reserve_state.observe_after(before, reserve_game.board, reserve_catalog);
    require(std::equal(expected_deck.begin(), expected_deck.end(),
                       reserve_game.board.decks[level].begin()) &&
                expected_deck.size() == reserve_game.board.decks[level].size(),
            "exact reveal changed the remaining physical deck order");
    require(
        reserve_state.matches_reference(reserve_game.board, reserve_catalog),
        "exact deck-reserve sidecar diverged from its oracle");

    // Keep playing until the originally hidden reserved card is purchased.
    // This covers the acquired-hidden delta as well as its ordinary rollback
    // representation; selecting the cheapest level-1 outcome keeps the
    // trajectory short and independent of a specific shuffled deck order.
    const int reserving_player = 0;
    bool purchased_hidden = false;
    for (int ply = 0; ply < 40 && !reserve_game.is_game_over(); ++ply) {
      const auto codes = reserve_game.legal_action_codes();
      require(!codes.empty(), "hidden-purchase trajectory ran out of actions");
      auto selected = codes.begin();
      int selected_score = -100000;
      for (auto it = codes.begin(); it != codes.end(); ++it) {
        const Action candidate = Action::unpack(*it);
        int score = 0;
        if (reserve_game.current_player() == reserving_player &&
            candidate.type == PURCHASE && candidate.card_id == selected_card) {
          score = 100000;
        } else if (candidate.type == TAKE_DIFFERENT ||
                   candidate.type == TAKE_SAME) {
          const Card &target = get_card(selected_card);
          for (int color = 0; color < 5; ++color) {
            const int deficit =
                std::max(0, static_cast<int>(target.cost[color]) -
                                static_cast<int>(
                                    reserve_game.board.players[reserving_player]
                                        .bonuses[color]) -
                                static_cast<int>(
                                    reserve_game.board.players[reserving_player]
                                        .gems[color]));
            const int useful = std::min<int>(candidate.take[color], deficit);
            score += reserve_game.current_player() == reserving_player
                         ? useful * 20
                         : -useful * 20;
            score -= candidate.return_gems[color] * 30;
          }
          score += 10;
        } else if (candidate.type == PASS) {
          score = -1000;
        } else {
          score = -100;
        }
        if (score > selected_score) {
          selected_score = score;
          selected = it;
        }
      }

      const Action chosen = Action::unpack(*selected);
      const auto transition = reserve_state.observe_before(reserve_game.board);
      require(reserve_game.apply_action_code_trusted(*selected, false),
              "hidden-purchase trajectory transition failed");
      reserve_state.observe_after(transition, reserve_game.board,
                                  reserve_catalog);
      require(reserve_state.active() &&
                  reserve_state.matches_reference(reserve_game.board,
                                                  reserve_catalog),
              "hidden-purchase sidecar diverged from its oracle");
      if (chosen.type == PURCHASE && chosen.card_id == selected_card) {
        purchased_hidden = true;
        break;
      }
    }
    require(purchased_hidden &&
                reserve_state.acquired_hidden().contains(selected_card),
            "purchased hidden card was not added to acquired-hidden state");
  }

  Game duplicate(7);
  const int duplicated = duplicate.board.visible[0][0];
  duplicate.board.begin_editor_mutation().decks[0][0] =
      static_cast<uint8_t>(duplicated);
  HiddenOutcomeCatalog duplicate_catalog;
  duplicate_catalog.remember_initial_position(duplicate);
  RevealSearchState fallback;
  require(!fallback.initialize(duplicate, duplicate_catalog) &&
              !fallback.active(),
          "noncanonical duplicate-card root did not use the fallback path");
  require(fallback.is_claimed(duplicate.board, duplicated),
          "fallback claimed-card scan changed semantics");
}

void test_reveal_solver_sidecar_restores_on_node_limit() {
  // A canonical root enables the sidecar.  The attacker's first move creates
  // blank visible slots, so the defender's non-exact search also traverses
  // oracle purchases (the defender's bonuses afford the hidden cards; oracle
  // reservations are not generated while the deck has cards, see
  // doc/mate_usage.md). Depth two keeps the root out of the last-move cut,
  // and the attacker (12 points, two bonuses and two gems of each colour: a
  // 3-point card is two tokens short, so no one-move win, but a take puts it
  // within reach) keeps the root out of the reach cut and the defender nodes
  // out of the last-reply cut. The deliberately small limit exits from a
  // nested branch; verify builds compare the restored root sidecar after the
  // exception is caught.
  Game game(0);
  Board &board = game.board.begin_editor_mutation();
  board.players[0].points = 12;
  board.players[0].gems = {2, 2, 2, 2, 2, 0};
  board.players[0].bonuses = {2, 2, 2, 2, 2};
  board.players[0].sync_packed();
  PlayerState &defender = board.players[1];
  defender.bonuses = {7, 7, 7, 7, 7};
  defender.sync_packed();
  RevealVerifiedSolver solver(0, 2, 20, 0.0);
  const auto result = solver.solve(game);
  if (result.unknown_reason != "node limit exceeded") {
    throw std::runtime_error(
        "reveal solver did not stop at the nested node limit: reason=" +
        result.reason + " unknown=" + result.unknown_reason +
        " nodes=" + std::to_string(result.stats.nodes) + " oracle=" +
        std::to_string(result.stats.oracle_purchase_actions +
                       result.stats.oracle_reserve_actions));
  }
  require(result.stats.oracle_purchase_actions +
                  result.stats.oracle_reserve_actions >
              0,
          "reveal solver node-limit path did not exercise oracle branches");
}

void test_incremental_reveal_search_state_random_differential() {
  if (!csplendor::solver_internal::config::
          incremental_reveal_search_state_enabled)
    return;
  for (uint64_t seed = 0; seed < 1000; ++seed) {
    Game game(seed);
    HiddenOutcomeCatalog catalog;
    catalog.remember_initial_position(game);
    RevealSearchState state;
    require(state.initialize(game, catalog),
            "random canonical root did not select reveal fast path");
    for (uint64_t ply = 0; ply < 4 && !game.is_game_over(); ++ply) {
      const auto codes = game.legal_action_codes();
      require(!codes.empty(), "random reveal differential found no action");
      const uint64_t code = codes[static_cast<size_t>(
          (seed * 0x9e3779b97f4a7c15ULL + ply * 17) % codes.size())];
      const auto before = state.observe_before(game.board);
      require(game.apply_action_code_trusted(code, false),
              "random reveal differential transition failed");
      state.observe_after(before, game.board, catalog);
      require(state.active() && state.matches_reference(game.board, catalog),
              "random reveal sidecar differed from scan oracle");
    }
  }
}

void test_recursive_scratch_lifetime() {
  struct Frame {
    std::vector<int> values;
    void clear() { values.clear(); }
  };
  using Scratch = csplendor::solver_internal::RecursionScratch<Frame>;
  Scratch scratch;
  const auto recurse = [&](auto &self, int depth) -> void {
    Scratch::Lease lease(scratch);
    auto &frame = lease.get();
    frame.values.assign(1 + depth % 91, depth);
    const auto *address = frame.values.data();
    if (depth)
      self(self, depth - 1);
    require(frame.values.data() == address && frame.values.back() == depth,
            "scratch growth invalidated or overwrote parent");
  };
  recurse(recurse, 256); // Much deeper than the bounded mate depth or 108 plies.
  require(scratch.active() == 0 && scratch.frames().size() == 257,
          "scratch did not unwind");
  const auto *address = scratch.frames().front()->values.data();
  recurse(recurse, 256);
  require(scratch.frames().front()->values.data() == address,
          "warm scratch lost capacity");
  try {
    Scratch::Lease outer(scratch);
    outer.get().values.push_back(42);
    Scratch::Lease inner(scratch);
    throw std::runtime_error("cancellation");
  } catch (const std::runtime_error &) {}
  require(scratch.active() == 0, "exception retained a scratch lease");
  Scratch copy(scratch);
  require(copy.active() == 0 && copy.frames().empty(),
          "solver copy retained scratch state");
  copy = scratch;
  Scratch::Lease lease(scratch);
  require(lease.get().values.empty(), "lease exposed stale values");
}

void test_proof_dag_builder_owns_limits() {
  RevealProofDagBuilder builder(1, 1);
  RevealVerifiedProofNode root;
  root.id = 0;
  require(builder.append_node(root) == 0 && builder.node_count() == 1,
          "proof builder did not own its root node");
  builder.append_edge(0, RevealVerifiedProofEdge{});

  bool node_limit = false;
  try {
    builder.append_node(RevealVerifiedProofNode{});
  } catch (const ProofDagBuildAborted &exc) {
    node_limit = std::string(exc.what()) == "proof DAG node limit exceeded";
  }
  require(node_limit, "proof DAG node boundary changed");

  bool edge_limit = false;
  try {
    builder.append_edge(0, RevealVerifiedProofEdge{});
  } catch (const ProofDagBuildAborted &exc) {
    edge_limit = std::string(exc.what()) == "proof DAG edge limit exceeded";
  }
  require(edge_limit, "proof DAG edge boundary changed");

  auto nodes = builder.release_nodes();
  require(nodes.size() == 1 && nodes[0].children.size() == 1 &&
              builder.node_count() == 0,
          "proof DAG release retained or lost owned state");
}

// doc/mate_usage.md「最終手の直接生成」: the winning last moves generated
// directly are exactly the legal codes whose turn ends at WIN_POINTS or more.
void test_winning_last_move_codes_match_filtered_legal_codes() {
  using csplendor::solver_internal::for_each_winning_last_move;
  using csplendor::solver_internal::points_at_turn_end;
  using csplendor::solver_internal::WIN_POINTS;
  std::mt19937_64 rng(2026);
  size_t compared = 0, winning = 0, direct = 0;
  const auto compare = [&](const Game &game) {
    const Board &board = game.board;
    const PlayerState &player = board.players[board.current_player];
    std::vector<uint64_t> expected;
    for (uint64_t code : game.legal_action_codes())
      if (points_at_turn_end(board, player, Action::unpack(code)) >= WIN_POINTS)
        expected.push_back(code);
    std::vector<uint64_t> actual;
    for_each_winning_last_move(game, [&](uint64_t code) { actual.push_back(code); });
    std::sort(expected.begin(), expected.end());
    std::sort(actual.begin(), actual.end());
    require(actual == expected, "winning last moves differ from the filtered legal codes");
    ++compared;
    winning += !expected.empty();
    direct += !csplendor::solver_internal::last_move_needs_all_actions(board);
  };
  for (uint64_t seed = 0; seed < 40; ++seed) {
    Game game(seed);
    for (int ply = 0; ply < 70 && !game.is_game_over(); ++ply) {
      const std::vector<uint64_t> codes = game.legal_action_codes();
      if (codes.empty())
        break;
      compare(game);
      for (int points : {12, 13, 14}) {
        Game probe = game.clone_light();
        probe.board.players[probe.current_player()].points = static_cast<uint8_t>(points);
        probe.board.invalidate_hash();
        compare(probe);
        probe.simple_payment_mode = true;
        compare(probe);
        // Every action wins once a noble is already within reach.
        PlayerState &rich = probe.board.players[probe.current_player()];
        rich.bonuses.fill(10);
        rich.sync_packed_bonuses_and_noble_eligibility();
        compare(probe);
      }
      game.apply_action_code_trusted(codes[rng() % codes.size()], false);
    }
  }
  require(compared > 1000 && winning > 200 && direct > 500,
          "winning last move differential covered too few positions");
}

} // namespace

// A solve() with fixed attacker moves refutes only under the restriction, so
// a later search reusing the exact table must not read those refutations
// (doc/mate_usage.md「制限つき探索と置換表」). P0 (12 points, bonuses that pay
// for every card, no noble on the board) wins at once by buying a level-3
// card; a fixed take does not.
void test_fixed_move_refutations_do_not_outlive_the_search() {
  Game game(0);
  Board &board = game.board.begin_editor_mutation();
  board.players[0].points = 12;
  board.players[0].bonuses = {10, 10, 10, 10, 10};
  board.players[0].sync_packed();
  board.nobles.clear(); // no noble ends a take at 15
  uint64_t take = UINT64_MAX;
  for (const Action &action : game.legal_actions())
    if (action.type == TAKE_DIFFERENT && take == UINT64_MAX)
      take = action.pack();
  require(take != UINT64_MAX, "the attacker can take tokens");
  RevealVerifiedSolver free_search(0, 1, 0, 0.0);
  require(free_search.solve(game).proven, "a level-3 purchase wins");
  RevealVerifiedSolver fixed(0, 1, 0, 0.0, {}, false, 100000, 500000, take,
                             false, 0, true, true);
  require(!fixed.solve(game).proven, "a fixed take does not win");
  require(fixed.solve_reusing_exact_cache(game, 1, 0, 0.0).proven,
          "the search after the fixed one is not restricted");
}

// A solve() over a subset of attacker actions (exhaustive_attacker_actions
// off: six takes, three reservations) refutes only that subset, so a later
// search reusing the exact table must not read its refutations. P0 (12
// points, red bonus 4, reserved card 51) mates in two only through a move
// outside the subset (Astra's counterexample, 2026-12-18).
void test_subset_refutations_do_not_outlive_the_search() {
  Game game(0);
  Board &board = game.board.begin_editor_mutation();
  board.bank = {4, 4, 4, 4, 4, 5};
  for (int level = 0; level < 3; ++level)
    for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot)
      board.visible[level][slot] = -1;
  for (int slot = 0; slot < 4; ++slot)
    board.visible[0][slot] = static_cast<int8_t>(slot);
  board.visible[2][0] = 89;
  for (auto &deck : board.decks)
    deck.clear();
  board.decks[0].push_back(4);
  board.decks[0].push_back(5);
  board.nobles.clear();
  board.current_player = 0;
  board.turn = 0;
  for (auto &player : board.players) {
    player.points = 0;
    player.bonuses = {0, 0, 0, 0, 0};
    player.gems = {0, 0, 0, 0, 0, 0};
    player.reserved_count = 0;
    player.sync_packed();
  }
  board.players[0].points = 12;
  board.players[0].bonuses = {0, 0, 0, 4, 0};
  board.players[0].reserved[0] = 51;
  board.players[0].reserved_is_hidden[0] = false;
  board.players[0].reserved_count = 1;
  board.players[0].sync_packed();
  RevealVerifiedSolver all(0, 2, 0, 0.0, {}, false, 100000, 500000, UINT64_MAX,
                           false, 0, true, true);
  require(all.solve(game).proven, "every attacker action: mate in two");
  RevealVerifiedSolver subset(0, 2, 0, 0.0, {}, false, 100000, 500000,
                              UINT64_MAX, false, 0, false, true);
  require(!subset.solve(game).proven, "the subset misses the mate");
  require(subset.solve_reusing_exact_cache(game, 2, 0, 0.0).proven,
          "the search after the subset one sees every action");
}

Game game_from_hex(const char *hex) {
  std::string bytes;
  for (const char *p = hex; p[0] && p[1]; p += 2)
    bytes.push_back(static_cast<char>(std::stoi(std::string(p, 2), nullptr, 16)));
  return csplendor::snapshot::deserialize(bytes);
}

// A noble choice ends the turn: the root split must hand its children one
// attacker move less, for either attacker (moved from the Python binding test
// removed in stage 1, doc/refactoring_plan_v3.md).
void test_root_split_noble_choice_ends_the_turn() {
  // P0 waits to choose a noble (9 + 3 = 12 points); card 71 then wins.
  const Game p0 = game_from_hex(
      "4353504c534e5000050005005a000c0001b7ca4404d4b5d4500000000000000000"
      "0100ff000000000000000000ffffffffffffffff47ffffff000000020702000000"
      "0000000a04040a0a09ffffff000000000101200000000000000000000000000000"
      "0102000000030000001a42808f3ddb8ab3");
  // P1 waits to choose a noble (12 + 3 = 15 points).
  const Game p1 = game_from_hex(
      "4353504c534e5000050005005a000c0001b7ca4404d4b5d4500000000001000000"
      "0100ff000000000000000000ffffffffffffffffffffffff000000020702000000"
      "000000000000000000000102000000030000000000000000000a04040a0a0cffff"
      "ff0000000001012000d01352b605545d4f");
  require(p0.board.waiting_noble && p0.current_player() == 0 &&
              p1.board.waiting_noble && p1.current_player() == 1,
          "noble fixtures do not wait for a noble choice");
  const auto split = [](const Game &game, int attacker, int depth) {
    RevealVerifiedSolver solver(attacker, depth, 0, 0.0, {}, false, 0, 0,
                                UINT64_MAX, false, 0, false, true);
    return solver.split_root(game, 250000);
  };
  for (const auto &[game, attacker, depth] :
       {std::tuple<const Game &, int, int>{p0, 0, 1}, {p0, 0, 2}, {p1, 1, 1}}) {
    const auto result = split(game, attacker, depth);
    require(result.complete && !result.edges.empty(), "noble root split is empty");
    for (const auto &edge : result.edges)
      require(edge.child_depth == depth - 1,
              "a noble choice did not end the attacker's turn in the root split");
  }
}

int main() {
  try {
    test_public_solver_value_contracts();
    test_recursive_scratch_lifetime();
    test_purchase_visit_diagnostics();
    test_common_search_values();
    test_reveal_score_order_and_locality();
    test_defender_reserve_order_depends_on_return_colour();
    test_solver_tt_layout_and_value_contracts();
    test_solver_tt_full_key_collision_contract();
    test_flat_memo_table_contract();
    test_line_table_is_bounded();
    test_recursive_path_lifo_guard();
    test_card_equivalence_classes_match_tuple_oracle();
    test_compact_forced_action_filter_order_and_caps();
    test_hidden_and_oracle_components();
    test_incremental_reveal_search_state_and_fallback();
    test_incremental_reveal_search_state_random_differential();
    test_reveal_solver_sidecar_restores_on_node_limit();
    test_proof_dag_builder_owns_limits();
    test_winning_last_move_codes_match_filtered_legal_codes();
    test_fixed_move_refutations_do_not_outlive_the_search();
    test_subset_refutations_do_not_outlive_the_search();
    test_root_split_noble_choice_ends_the_turn();
  } catch (const std::exception &exc) {
    std::cerr << exc.what() << '\n';
    return 1;
  }
  return 0;
}
