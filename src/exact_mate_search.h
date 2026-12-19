#ifndef CSPLENDOR_EXACT_MATE_SEARCH_H
#define CSPLENDOR_EXACT_MATE_SEARCH_H

// The depth sweeps of the reveal-verified mate search (doc/mate_usage.md,
// 「深さ掃引」): exact_mate_search proves the shallowest mate depth (every
// attacker move, every concrete reveal; a depth is passed only once it is
// refuted), anytime_mate_search looks for any proof within the budget. Free
// of Python so the WASM build can call them; root_mate_probe uses
// exact_mate_search for its endgame sweep, and csplendor.mate_depth wraps
// both.

#include "action_encoder_v5.h"
#include "card_data.h"
#include "game.h"
#include "noble_data.h"
#include "parallel_mate_solver.h"
#include "reveal_verified_solver.h"
#include "solver_memory_budget.h"
#include "solver_win_threshold.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace csplendor {

// A cheap, sound proof that the attacker can never win. `kind` is empty when
// there is none, "terminal_non_attacker_result" when the game is over
// without the attacker winning (`winner`), or
// "attacker_score_ceiling_below_win_threshold" when every card and noble it
// could still gain cannot lift it to solver_internal::WIN_POINTS.
struct PermanentNoMateCertificate {
  std::string kind;
  int winner = -1;
  int current_score = 0;
  int maximum_additional_card_points = 0;
  int maximum_additional_noble_points = 0;
  int score_ceiling = 0;
};

inline PermanentNoMateCertificate permanent_no_mate_certificate(const Game &game, int attacker) {
  PermanentNoMateCertificate certificate;
  if (game.is_game_over()) {
    if (game.winner() != attacker) {
      certificate.kind = "terminal_non_attacker_result";
      certificate.winner = game.winner();
    }
    return certificate;
  }
  const Board &board = game.board;
  int card_points = 0;
  for (const auto &level : board.visible)
    for (int8_t card : level)
      if (card >= 0)
        card_points += get_card(card).points;
  for (const auto &deck : board.decks)
    for (uint8_t card : deck)
      card_points += get_card(card).points;
  // An opponent's reservation never returns to the market.
  for (int8_t card : board.players[attacker].reserved)
    if (card >= 0)
      card_points += get_card(card).points;
  int noble_points = 0;
  for (uint8_t noble : board.nobles)
    noble_points += get_noble(noble).points;
  const int current_score = board.players[attacker].points;
  const int ceiling = current_score + card_points + noble_points;
  if (ceiling < solver_internal::WIN_POINTS) {
    certificate.kind = "attacker_score_ceiling_below_win_threshold";
    certificate.current_score = current_score;
    certificate.maximum_additional_card_points = card_points;
    certificate.maximum_additional_noble_points = noble_points;
    certificate.score_ceiling = ceiling;
  }
  return certificate;
}

struct ExactMateSearchConfig {
  int attacker = 0;
  int min_depth = 1;
  int max_depth = 3;
  uint64_t max_nodes = 0;          // cumulative over all depths, 0 = unlimited
  // Cumulative over all depths; 0 or less = unlimited. NaN stops
  // exact_mate_search before its first depth and leaves anytime_mate_search
  // unlimited (the former Python sweeps).
  double time_limit_seconds = 0.0;
  // Table cap; 0 = from memory_budget_bytes (0 = the free memory), fixed once
  // per call (doc/mate_usage.md「探索のメモリ予算」).
  size_t max_memo_states = 0;
  uint64_t memory_budget_bytes = 0;
  // Threads of each depth's search (doc/mate_usage.md「並列の詰み探索」):
  // 1 = the serial search, 0 = default_mate_jobs().
  unsigned jobs = 1;
  // The root move to prove (Action::pack(); the attacker must be to move),
  // UINT64_MAX = any (no legal move packs to it; the Python wrapper checks
  // its argument before it gets here).
  uint64_t required_root_action = UINT64_MAX;
  std::vector<uint64_t> preferred_attacker_actions; // tried first
  // The proof DAG of the mate (exact_mate_search only, not with a restricted
  // probe).
  bool include_proof_dag = false;
  size_t proof_dag_node_limit = 100000;
  size_t proof_dag_edge_limit = 500000;
  // Move ordering (doc/mate_usage.md「外部評価による手の順序表と探り」).
  // attacker_restrict_top_k > 0 and no_take_probe make a restricted probe:
  // a proof stays sound, a failed depth refutes nothing.
  std::shared_ptr<const PositionOrderHints> order_hints;
  int attacker_restrict_top_k = 0;
  bool no_take_probe = false;
  bool line_transplant = true;
  std::shared_ptr<solver_internal::RevealSearchCancellationToken> cancellation_token;
};

struct ExactMateAttempt {
  int depth = 0;
  // "mate", "no_mate" (refuted) or "unknown"; "inconclusive" when the search
  // could not refute (a restricted probe, or any failure of the anytime
  // sweep).
  std::string status;
  RevealVerifiedSearchResult search;
};

struct ExactMateSearchResult {
  // exact_mate_search: "mate", "no_mate_within_max_depth", "unknown" or
  // "permanent_no_mate"; anytime_mate_search: "mate", "no_mate_found" or
  // "permanent_no_mate".
  std::string status;
  std::string stop_reason;
  int mate_depth = -1;
  int last_completed_depth = -1;           // the deepest refuted or proven depth
  int verified_no_mate_through_depth = -1; // the deepest refuted depth
  bool exact = true;                       // false for a restricted probe
  unsigned jobs = 1;                       // resolved config.jobs
  PermanentNoMateCertificate certificate;
  std::vector<ExactMateAttempt> attempts;
  std::vector<RevealVerifiedLineEntry> line; // principal line of the mate
  bool has_winning_root_action = false;
  uint64_t winning_root_action = 0; // Action::pack()
  int winning_root_action_id = -1;  // ActionEncoderV5 id (attacker to move)
  uint64_t nodes = 0;               // over all attempts
  double elapsed_ms = 0.0;
};

namespace mate_sweep_internal {

using Clock = std::chrono::steady_clock;

inline double seconds_since(Clock::time_point started) {
  return std::chrono::duration<double>(Clock::now() - started).count();
}

inline bool restricted_probe(const ExactMateSearchConfig &config) {
  return (config.order_hints && config.attacker_restrict_top_k > 0) || config.no_take_probe;
}

inline void check_config(const Game &game, const ExactMateSearchConfig &config) {
  if (config.attacker < 0 || config.attacker >= Board::NUM_PLAYERS)
    throw std::invalid_argument("attacker must be 0 or 1");
  if (config.min_depth < 0 || config.max_depth < config.min_depth)
    throw std::invalid_argument("depth range must satisfy 0 <= min_depth <= max_depth");
  if (config.required_root_action == UINT64_MAX)
    return;
  if (game.current_player() != config.attacker)
    throw std::invalid_argument("required_root_action requires attacker to move");
  for (const Action &action : game.legal_actions())
    if (action.pack() == config.required_root_action)
      return;
  throw std::invalid_argument("required_root_action must be legal in the root state");
}

// The common start of both sweeps: the result skeleton, or the certificate.
inline ExactMateSearchResult start(const Game &game, const ExactMateSearchConfig &config) {
  ExactMateSearchResult result;
  result.jobs = resolve_mate_jobs(config.jobs);
  result.certificate = permanent_no_mate_certificate(game, config.attacker);
  if (!result.certificate.kind.empty()) {
    result.status = "permanent_no_mate";
    result.stop_reason = result.certificate.kind;
  }
  return result;
}

inline RevealVerifiedSearchResult solve_depth(const Game &game, const ExactMateSearchConfig &config,
                                              int depth, uint64_t max_nodes, double seconds,
                                              size_t max_memo_states, bool exhaustive,
                                              bool exact_reveals) {
  RevealVerifiedSolver solver(config.attacker, depth, max_nodes, seconds,
                              config.preferred_attacker_actions,
                              exact_reveals && config.include_proof_dag,
                              config.proof_dag_node_limit, config.proof_dag_edge_limit,
                              config.required_root_action, false, 0, exhaustive, exact_reveals,
                              config.cancellation_token);
  solver.set_line_transplant(config.line_transplant);
  solver.set_no_take_probe(config.no_take_probe);
  solver.set_max_memo_states(max_memo_states);
  solver.set_jobs(config.jobs);
  if (config.order_hints)
    solver.set_order_hints(config.order_hints, config.attacker_restrict_top_k);
  return solver.solve(game);
}

// Records a proven attempt's line and root move.
inline void finish(const Game &game, const ExactMateSearchConfig &config,
                   ExactMateSearchResult &result, Clock::time_point started) {
  if (result.mate_depth >= 0)
    result.line = result.attempts.back().search.line;
  if (!result.line.empty()) {
    result.has_winning_root_action = true;
    result.winning_root_action = result.line.front().action_code;
    if (game.current_player() == config.attacker)
      for (const Action &action : game.legal_actions())
        if (action.pack() == result.winning_root_action) {
          result.winning_root_action_id = ActionEncoderV5::encode(action, game);
          break;
        }
  }
  result.elapsed_ms = seconds_since(started) * 1000.0;
}

} // namespace mate_sweep_internal

// Consecutive depths until a sound stop: a mate, an undecided depth, the
// cumulative budget or max_depth. Only a refuted depth advances to the next
// (refutation says nothing about deeper bounds, so repeated refutations
// never become a permanent no-mate; only the certificate does). A
// restricted probe refutes nothing: a failed depth is "inconclusive" and
// the sweep goes on unless the budget ran out or the search was cancelled.
inline ExactMateSearchResult exact_mate_search(const Game &game,
                                               const ExactMateSearchConfig &config) {
  using namespace mate_sweep_internal;
  check_config(game, config);
  const bool restricted = restricted_probe(config);
  if (restricted && config.include_proof_dag)
    throw std::invalid_argument("a restricted probe cannot build a proof DAG");
  const size_t max_memo_states =
      resolve_max_memo_states(config.max_memo_states, config.memory_budget_bytes);
  const auto started = Clock::now();
  ExactMateSearchResult result = start(game, config);
  if (!result.certificate.kind.empty()) {
    result.verified_no_mate_through_depth = config.max_depth;
    result.elapsed_ms = seconds_since(started) * 1000.0;
    return result;
  }
  result.exact = !restricted;
  result.status = "no_mate_within_max_depth";
  result.stop_reason = "max_depth_reached";
  // A NaN limit is a limit that is never met (as the former Python sweep):
  // the sweep stops before the first depth. Zero and below are unlimited.
  const bool timed = !(config.time_limit_seconds <= 0.0);
  // 64 bits: max_depth may be INT_MAX.
  for (int64_t next = config.min_depth; next <= config.max_depth; ++next) {
    const int depth = static_cast<int>(next);
    if (config.max_nodes != 0 && result.nodes >= config.max_nodes) {
      result.status = "unknown";
      result.stop_reason = "cumulative node limit exceeded";
      break;
    }
    const double remaining_time = timed ? config.time_limit_seconds - seconds_since(started) : 0.0;
    if (timed && !(remaining_time > 0.0)) {
      result.status = "unknown";
      result.stop_reason = "cumulative time limit exceeded";
      break;
    }
    const uint64_t remaining_nodes = config.max_nodes == 0 ? 0 : config.max_nodes - result.nodes;
    ExactMateAttempt &attempt = result.attempts.emplace_back();
    attempt.depth = depth;
    attempt.search = solve_depth(game, config, depth, remaining_nodes, remaining_time,
                                 max_memo_states, !restricted, true);
    result.nodes += attempt.search.stats.nodes;
    const std::string &unknown = attempt.search.unknown_reason;
    attempt.status = attempt.search.proven ? "mate" : !unknown.empty() ? "unknown" : "no_mate";
    if (attempt.search.proven) {
      result.status = "mate";
      result.stop_reason = "mate_proven";
      result.mate_depth = depth;
      result.last_completed_depth = depth;
      break;
    }
    if (restricted) {
      attempt.status = "inconclusive";
      result.status = "unknown";
      result.stop_reason = "restricted_probe_exhausted";
      if (unknown.find("limit") != std::string::npos ||
          unknown.find("cancel") != std::string::npos) {
        result.stop_reason = unknown;
        break;
      }
      continue;
    }
    if (!unknown.empty()) {
      result.status = "unknown";
      result.stop_reason = unknown;
      break;
    }
    // This depth is conclusively refuted; only now is the next one sound.
    result.last_completed_depth = depth;
    result.verified_no_mate_through_depth = depth;
  }
  finish(game, config, result, started);
  return result;
}

// Progressively deeper searches for a sound mate, without proving
// minimality (the latency-oriented mode of an AI): each depth gets the
// remaining budget divided by the depths left, blank reveals and the
// ordered attacker moves; a failure is "inconclusive" and the next depth is
// tried. Only a proof is actionable; nothing is ever refuted.
inline ExactMateSearchResult anytime_mate_search(const Game &game,
                                                 const ExactMateSearchConfig &config) {
  using namespace mate_sweep_internal;
  check_config(game, config);
  if (config.include_proof_dag)
    throw std::invalid_argument("the anytime sweep cannot build a proof DAG");
  const size_t max_memo_states =
      resolve_max_memo_states(config.max_memo_states, config.memory_budget_bytes);
  const auto started = Clock::now();
  ExactMateSearchResult result = start(game, config);
  result.exact = false;
  if (!result.certificate.kind.empty())
    return result;
  result.status = "no_mate_found";
  result.stop_reason = "max_depth_reached_without_proof";
  // 64 bits: max_depth may be INT_MAX. Only a positive limit is a limit
  // (NaN is unlimited, as the former Python sweep).
  for (int64_t next = config.min_depth; next <= config.max_depth; ++next) {
    const int depth = static_cast<int>(next);
    const int64_t attempts_left = int64_t{config.max_depth} - next + 1;
    if (config.max_nodes != 0 && result.nodes >= config.max_nodes) {
      result.stop_reason = "cumulative node limit exceeded";
      break;
    }
    double remaining_time = 0.0;
    if (config.time_limit_seconds > 0.0) {
      remaining_time = config.time_limit_seconds - seconds_since(started);
      if (remaining_time <= 0.0) {
        result.stop_reason = "cumulative time limit exceeded";
        break;
      }
    }
    if (config.cancellation_token && config.cancellation_token->is_cancelled()) {
      result.stop_reason = "search cancelled";
      break;
    }
    const uint64_t attempt_nodes =
        config.max_nodes == 0
            ? 0
            : std::max<uint64_t>(1, (config.max_nodes - result.nodes) /
                                        static_cast<uint64_t>(attempts_left));
    ExactMateAttempt &attempt = result.attempts.emplace_back();
    attempt.depth = depth;
    attempt.search = solve_depth(game, config, depth, attempt_nodes,
                                 remaining_time / static_cast<double>(attempts_left),
                                 max_memo_states, false, false);
    result.nodes += attempt.search.stats.nodes;
    attempt.status = attempt.search.proven ? "mate" : "inconclusive";
    if (attempt.search.proven) {
      result.status = "mate";
      result.stop_reason = "mate_proven";
      result.mate_depth = depth;
      break;
    }
    if (attempt.search.unknown_reason == "search cancelled") {
      result.stop_reason = "search cancelled";
      break;
    }
  }
  finish(game, config, result, started);
  return result;
}

} // namespace csplendor

#endif // CSPLENDOR_EXACT_MATE_SEARCH_H
