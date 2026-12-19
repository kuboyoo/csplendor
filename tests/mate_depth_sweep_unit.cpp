// Depth sweeps of the mate search (doc/mate_usage.md「深さ掃引」): the
// soundness of exact_mate_search and anytime_mate_search on random endgames,
// serial and parallel. Run under the sanitizers in CI; the exact return
// values are locked by tests/test_mate_depth_golden.py.
#include "exact_mate_search.h"
#include "game.h"
#include "reveal_verified_solver.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>

namespace {

using csplendor::ExactMateSearchConfig;
using csplendor::ExactMateSearchResult;
using csplendor::solver_internal::RevealSearchCancellationToken;

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

Game random_endgame(uint64_t seed, int target) {
  Game game(seed);
  std::mt19937_64 rng(seed);
  while (!game.is_game_over() && game.board.players[0].points < target &&
         game.board.players[1].points < target) {
    const auto actions = game.legal_actions();
    game.apply(actions[rng() % actions.size()], false);
  }
  return game;
}

ExactMateSearchConfig sweep(int attacker, int max_depth, unsigned jobs) {
  ExactMateSearchConfig config;
  config.attacker = attacker;
  config.min_depth = 1;
  config.max_depth = max_depth;
  config.max_memo_states = 200000;
  config.jobs = jobs;
  return config;
}

bool proves(const Game &game, int attacker, int depth, uint64_t root_action) {
  RevealVerifiedSolver solver(attacker, depth, 0, 0.0, {}, false, 100000, 500000,
                              root_action, false, 0, true, true);
  solver.set_max_memo_states(200000);
  return solver.solve(game).proven;
}

// Every attempt below the stop is refuted, a mate is minimal and its first
// move is proven again, and the threads change no verdict.
void test_exact_sweep_is_sound() {
  int mates = 0, refuted = 0;
  for (uint64_t seed = 1; seed <= 16; ++seed) {
    const Game game = random_endgame(seed, 10 + static_cast<int>(seed % 3));
    if (game.is_game_over())
      continue;
    const int attacker = game.current_player();
    const ExactMateSearchResult serial = exact_mate_search(game, sweep(attacker, 3, 1));
    const std::string where = "seed " + std::to_string(seed) + ": ";
    require(serial.status == "mate" || serial.status == "no_mate_within_max_depth" ||
                serial.status == "permanent_no_mate",
            where + "no limit, no unknown");
    require(serial.exact && serial.jobs == 1, where + "a serial exact sweep");
    uint64_t nodes = 0;
    for (size_t index = 0; index < serial.attempts.size(); ++index) {
      const auto &attempt = serial.attempts[index];
      require(attempt.depth == 1 + static_cast<int>(index), where + "consecutive depths");
      require(attempt.status == (attempt.search.proven ? "mate" : "no_mate"),
              where + "an attempt is proven or refuted");
      nodes += attempt.search.stats.nodes;
    }
    require(nodes == serial.nodes, where + "nodes are the attempts' sum");
    if (serial.status == "mate") {
      ++mates;
      // -1: a mate at the first depth refutes nothing.
      require(serial.verified_no_mate_through_depth ==
                  (serial.mate_depth == 1 ? -1 : serial.mate_depth - 1),
              where + "every shallower depth is refuted");
      require(serial.last_completed_depth == serial.mate_depth, where + "the mate completes");
      if (serial.has_winning_root_action)
        require(proves(game, attacker, serial.mate_depth, serial.winning_root_action),
                where + "the first move is proven again");
    } else if (serial.status == "no_mate_within_max_depth") {
      ++refuted;
      require(serial.verified_no_mate_through_depth == 3 && serial.mate_depth == -1,
              where + "every depth is refuted");
    }
    const ExactMateSearchResult parallel = exact_mate_search(game, sweep(attacker, 3, 4));
    require(parallel.status == serial.status && parallel.mate_depth == serial.mate_depth &&
                parallel.verified_no_mate_through_depth == serial.verified_no_mate_through_depth,
            where + "the threads change no verdict");

    // The anytime sweep never claims more than the exact one.
    const ExactMateSearchResult anytime = anytime_mate_search(game, sweep(attacker, 3, 4));
    require(anytime.status == (serial.status == "no_mate_within_max_depth" ? "no_mate_found"
                                                                           : serial.status),
            where + "the anytime sweep finds the same mates");
    require(anytime.mate_depth >= serial.mate_depth, where + "the exact mate is minimal");
    require(anytime.verified_no_mate_through_depth == -1 && !anytime.exact,
            where + "the anytime sweep refutes nothing");
  }
  require(mates >= 2 && refuted >= 2, "both verdicts are covered");
}

void test_budgets_cancellation_and_restricted_probes() {
  // The first endgame whose complete serial sweep needs some search; half its
  // nodes stop the sweep before its end.
  Game game(0);
  ExactMateSearchResult full;
  for (uint64_t seed = 1; full.nodes < 200; ++seed) {
    require(seed < 40, "an endgame that needs a search");
    game = random_endgame(seed, 11);
    if (!game.is_game_over())
      full = exact_mate_search(game, sweep(game.current_player(), 4, 1));
  }
  const int attacker = game.current_player();
  ExactMateSearchConfig limited = sweep(attacker, 4, 1);
  limited.max_nodes = full.nodes / 2;
  const ExactMateSearchResult nodes = exact_mate_search(game, limited);
  require(nodes.status == "unknown" && (nodes.stop_reason == "node limit exceeded" ||
                                        nodes.stop_reason == "cumulative node limit exceeded"),
          "a node budget stops the sweep: " + nodes.stop_reason);

  ExactMateSearchConfig cancelled = sweep(attacker, 4, 4);
  cancelled.cancellation_token = std::make_shared<RevealSearchCancellationToken>();
  cancelled.cancellation_token->request_cancel();
  const ExactMateSearchResult exact = exact_mate_search(game, cancelled);
  require(exact.status == "unknown" && exact.stop_reason == "search cancelled",
          "a cancelled exact sweep is undecided");
  const ExactMateSearchResult anytime = anytime_mate_search(game, cancelled);
  require(anytime.attempts.empty() && anytime.stop_reason == "search cancelled",
          "a cancelled anytime sweep starts no depth");

  ExactMateSearchConfig probe = sweep(attacker, 3, 4);
  probe.no_take_probe = true;
  const ExactMateSearchResult restricted = exact_mate_search(game, probe);
  require(!restricted.exact && restricted.verified_no_mate_through_depth == -1,
          "a restricted probe refutes nothing");
  for (const auto &attempt : restricted.attempts)
    require(attempt.status == "mate" || attempt.status == "inconclusive",
            "a restricted attempt is a mate or inconclusive");
  probe.include_proof_dag = true;
  bool rejected = false;
  try {
    exact_mate_search(game, probe);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  require(rejected, "a restricted probe cannot build a proof DAG");
}

void test_certificate_and_required_root_action() {
  Game game = random_endgame(5, 99);
  require(game.is_game_over(), "the game is played to its end");
  const int loser = 1 - game.winner();
  const ExactMateSearchResult finished = exact_mate_search(game, sweep(loser, 3, 1));
  require(finished.status == "permanent_no_mate" &&
              finished.stop_reason == "terminal_non_attacker_result" &&
              finished.certificate.winner == game.winner() && finished.attempts.empty() &&
              finished.verified_no_mate_through_depth == 3,
          "a lost game is a permanent no-mate");
  const ExactMateSearchResult lost = anytime_mate_search(game, sweep(loser, 3, 1));
  require(lost.status == "permanent_no_mate" && !lost.exact,
          "the anytime sweep checks the certificate too, and is never exact");

  const Game open = random_endgame(7, 10);
  ExactMateSearchConfig required = sweep(1 - open.current_player(), 2, 1);
  required.required_root_action = open.legal_actions().front().pack();
  bool rejected = false;
  try {
    exact_mate_search(open, required);
  } catch (const std::invalid_argument &exc) {
    rejected = std::string(exc.what()) == "required_root_action requires attacker to move";
  }
  require(rejected, "a required root move needs the attacker to move");
}

// The limits at their edges: no clock is read for these results.
void test_limit_edges() {
  const Game game = random_endgame(7, 10);
  const int attacker = game.current_player();
  ExactMateSearchConfig nan = sweep(attacker, 3, 1);
  nan.time_limit_seconds = std::numeric_limits<double>::quiet_NaN();
  const ExactMateSearchResult never = exact_mate_search(game, nan);
  require(never.status == "unknown" && never.stop_reason == "cumulative time limit exceeded" &&
              never.attempts.empty(),
          "a NaN limit stops the exact sweep before its first depth");
  require(anytime_mate_search(game, nan).stop_reason != "cumulative time limit exceeded",
          "a NaN limit leaves the anytime sweep unlimited");

  // INT_MAX depths: the depth arithmetic must not overflow (UBSan).
  ExactMateSearchConfig deep = sweep(attacker, std::numeric_limits<int>::max(), 1);
  deep.min_depth = 0;
  deep.max_nodes = 5;
  for (auto search : {&csplendor::exact_mate_search, &csplendor::anytime_mate_search}) {
    const ExactMateSearchResult result = search(game, deep);
    require(!result.attempts.empty() && result.nodes >= 1, "the deep sweep searches");
  }
}

} // namespace

int main() {
  try {
    test_exact_sweep_is_sound();
    test_budgets_cancellation_and_restricted_probes();
    test_certificate_and_required_root_action();
    test_limit_edges();
  } catch (const std::exception &exc) {
    std::cerr << "mate_depth_sweep_unit: " << exc.what() << "\n";
    return 1;
  }
  std::cout << "mate_depth_sweep_unit: ok\n";
  return 0;
}
