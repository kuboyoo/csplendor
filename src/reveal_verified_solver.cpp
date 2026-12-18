#include "reveal_verified_solver.h"
#include "action.h"
#include "move_generator.h"
#include "parallel_mate_solver.h"
#include "perf_counters.h"
#include "reveal_solver_components.h"
#include "rule_transition.h"
#include "solver_action_filter.h"
#include "solver_card_equivalence.h"
#include "solver_line_table.h"
#include "solver_memory_budget.h"
#include "solver_path.h"
#include "solver_reveal_order.h"
#include "solver_search_scratch.h"
#include "solver_tt_types.h"
#include "solver_win_threshold.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using csplendor::solver_internal::ActionOrderKey;
using csplendor::solver_internal::CardEquivalenceMask;
using csplendor::solver_internal::CardList;
using csplendor::solver_internal::ForceStatus;
using csplendor::solver_internal::HiddenCards;
using csplendor::solver_internal::HiddenOutcomeCatalog;
using csplendor::solver_internal::OracleActionMetadata;
using csplendor::solver_internal::ProofDagBuildAborted;
using csplendor::solver_internal::RevealProofDagBuilder;
using csplendor::solver_internal::RevealSearchCancellationToken;
using csplendor::solver_internal::RevealSearchState;
using csplendor::solver_internal::ScopedPathEntry;
using csplendor::solver_internal::SearchLimit;
using csplendor::solver_internal::SearchLimitExceeded;
using csplendor::solver_internal::StateKeyCore;
using csplendor::solver_internal::TerminalResult;
using csplendor::solver_internal::attacker_may_reach_win_in_two_moves;
using csplendor::solver_internal::can_win_this_turn;
using csplendor::solver_internal::last_move_cut_applies;
using csplendor::solver_internal::max_noble_points;
using csplendor::solver_internal::reach_cut_applies;
using csplendor::solver_internal::score_after_purchase;

class RevealVerifiedSolver::Impl {
public:
  Impl(int attacker, int depth, uint64_t max_nodes, double time_limit_seconds,
       std::vector<uint64_t> preferred_attacker_actions, bool include_proof_dag,
       size_t proof_dag_node_limit, size_t proof_dag_edge_limit,
       uint64_t required_root_action, bool strict_preferred_attacker_actions,
       size_t strict_preferred_attacker_prefix,
       bool exhaustive_attacker_actions, bool exact_reveal_search,
       std::shared_ptr<RevealSearchCancellationToken> cancellation_token)
      : attacker_(attacker), depth_(depth), max_nodes_(max_nodes),
        limits_(max_nodes, time_limit_seconds, std::move(cancellation_token)),
        preferred_attacker_actions_(std::move(preferred_attacker_actions)),
        include_proof_dag_(include_proof_dag),
        proof_builder_(proof_dag_node_limit, proof_dag_edge_limit),
        required_root_action_(required_root_action),
        strict_preferred_attacker_actions_(strict_preferred_attacker_actions),
        strict_preferred_attacker_prefix_(strict_preferred_attacker_prefix),
        exhaustive_attacker_actions_(exhaustive_attacker_actions),
        exact_reveal_search_(exact_reveal_search) {}

  RevealVerifiedSearchResult solve(const Game &input) {
    max_cache_states_ = 0;
    Game game = begin_search(input);
    const ForgetRestrictedRefutations forget_restricted_refutations{*this};

    RevealVerifiedSearchResult result;
    result.attacker = attacker_;
    result.depth = depth_;
    parallel_jobs_ = 1;
    try {
      const ForceStatus status = search_root(game, exact_reveal_search_);
      result.proven = status == ForceStatus::PROVEN;
      result.reason = result.proven ? "all_reveals_verified"
                                    : "candidate_mate_not_verified";
      result.line = principal_line(exact_reveal_search_);
      // After a parallel search the DAG is built by the serial search over
      // this solver's own (empty) tables, which re-proves it; the shared
      // tables are freed first.
      release_shared_tables();
      if (result.proven && include_proof_dag_)
        result.proof_dag = build_proof_dag();
    } catch (const SearchLimitExceeded &exc) {
      result.reason = exc.what();
      result.unknown_reason = exc.what();
    }
    release_shared_tables();
    verify_reveal_state(game);

    stats_.elapsed_ms = limits_.elapsed_ms();
    result.memoized_states =
        parallel_jobs_ > 1 ? parallel_memoized_states_
                           : (exact_reveal_search_ ? exact_memo_.size()
                                                   : memo_.size());
    result.jobs = parallel_jobs_;
    result.stats = stats_;
    return result;
  }

  RevealVerifiedSearchResult solve_reusing_exact_cache(
      const Game &input, int depth, uint64_t max_nodes,
      double time_limit_seconds,
      std::vector<uint64_t> preferred_attacker_actions,
      std::shared_ptr<RevealSearchCancellationToken> cancellation_token,
      size_t max_cache_states) {
    depth_ = depth;
    max_nodes_ = max_nodes;
    limits_ = SearchLimit(max_nodes, time_limit_seconds,
                          std::move(cancellation_token));
    preferred_attacker_actions_ = std::move(preferred_attacker_actions);
    required_root_action_ = UINT64_MAX;
    strict_preferred_attacker_actions_ = false;
    strict_preferred_attacker_prefix_ = 0;
    exhaustive_attacker_actions_ = true;
    exact_reveal_search_ = true;
    include_proof_dag_ = false;
    max_cache_states_ = max_cache_states;

    Game game = begin_search(input, false);
    // Keep the carried-over table at most half of the flush cap, so that the
    // first new entries do not flush everything the session retained.
    trim_exact_cache(std::min(max_cache_states, std::max<size_t>(1, memo_cap_ / 2)));
    RevealVerifiedSearchResult result;
    result.attacker = attacker_;
    result.depth = depth_;
    const ForgetRestrictedRefutations forget_restricted_refutations{*this};
    try {
      DepthPath path(path_reserve_capacity(depth_));
      const ForceStatus status = forced_win(game, path, depth_, true, true);
      result.proven = status == ForceStatus::PROVEN;
      result.reason = result.proven ? "all_reveals_verified"
                                    : "candidate_mate_not_verified";
      result.line = principal_line(true);
    } catch (const SearchLimitExceeded &exc) {
      result.reason = exc.what();
      result.unknown_reason = exc.what();
    }
    verify_reveal_state(game);

    stats_.elapsed_ms = limits_.elapsed_ms();
    trim_exact_cache(max_cache_states);
    result.memoized_states = exact_memo_.size();
    result.stats = stats_;
    return result;
  }

  NearMateResult near_mate_public(const Game &input, bool root_exact,
                                  double alpha, double beta,
                                  uint64_t required_root_action) {
    near_required_root_ = required_root_action;
    NearMateResult result = near_mate(input, root_exact, alpha, beta);
    near_required_root_ = UINT64_MAX;
    return result;
  }

  void set_line_transplant(bool enabled) { line_transplant_ = enabled; }
  void set_jobs(unsigned jobs) { jobs_ = jobs; }
  void set_max_memo_states(size_t limit) {
    max_memo_states_ = limit;
  }
  void set_no_take_probe(bool enabled) { no_take_probe_ = enabled; }

  void set_order_hints(std::shared_ptr<const PositionOrderHints> hints,
                       int attacker_restrict_top_k) {
    order_hints_ = std::move(hints);
    hint_restrict_top_k_ = std::max(0, attacker_restrict_top_k);
  }

  void clear_exact_cache() { exact_memo_.clear(); }

  // A search that drops or fixes attacker actions (a subset without
  // exhaustive_attacker_actions, no-take probe, top-k hints, the required
  // root action, the strict prefix) proves soundly but refutes only its
  // restricted game. Its refutations must not outlive the search in the exact
  // table a later search on this solver reuses.
  bool restricted_attacker_actions() const {
    return !exhaustive_attacker_actions_ || no_take_probe_ ||
           (order_hints_ && hint_restrict_top_k_ > 0) ||
           required_root_action_ != UINT64_MAX ||
           strict_preferred_prefix() > 0;
  }

  // Runs on every exit of a search, including exceptions other than search
  // limits.
  struct ForgetRestrictedRefutations {
    Impl &impl;
    ~ForgetRestrictedRefutations() {
      if (impl.restricted_attacker_actions())
        impl.forget_exact_refutations();
    }
  };

  void forget_exact_refutations() {
    exact_memo_.erase_if([](const ExactDepthStateKey &,
                            const PersistentEntry &entry) {
      return entry.status() == ForceStatus::REFUTED;
    });
  }

  void trim_exact_cache(size_t max_cache_states) {
    if (!max_cache_states || exact_memo_.size() <= max_cache_states)
      return;

    std::vector<uint64_t> touches;
    touches.reserve(exact_memo_.size());
    exact_memo_.for_each(
        [&](const ExactDepthStateKey &, const PersistentEntry &entry) {
          touches.push_back(entry.last_touched());
        });
    const size_t remove_count = exact_memo_.size() - max_cache_states;
    std::nth_element(touches.begin(), touches.begin() + remove_count,
                     touches.end());
    const uint64_t keep_from = touches[remove_count];
    exact_memo_.erase_if(
        [&](const ExactDepthStateKey &, const PersistentEntry &entry) {
          return entry.last_touched() < keep_from;
        });
    // last_touched is normally unique.  This also handles generation-zero
    // aggregate entries and counter wrap without exceeding the hard bound.
    size_t excess = exact_memo_.size() - max_cache_states;
    exact_memo_.erase_if(
        [&](const ExactDepthStateKey &, const PersistentEntry &entry) {
          if (excess == 0 || entry.last_touched() != keep_from)
            return false;
          --excess;
          return true;
        });
  }

  size_t exact_cache_size() const noexcept { return exact_memo_.size(); }

  RevealVerifiedFrontierResult expand_frontier(const Game &input,
                                               size_t edge_limit) {
    Game game = begin_search(input);

    RevealVerifiedFrontierResult result;
    result.attacker = attacker_;
    result.depth = depth_;
    result.player = game.current_player();
    result.winner = game.winner();
    result.waiting_noble = game.board.waiting_noble;
    result.waiting_return = game.board.waiting_return;
    result.kind = game.is_game_over()             ? "terminal"
                  : can_resolve_final_round(game) ? "final_round_summary"
                                                  : "state";
    if (game.is_game_over()) {
      result.resolution =
          game.winner() == attacker_ ? "attacker_win" : "non_attacker_win";
    }
    try {
      DepthPath path(path_reserve_capacity(depth_));
      const ForceStatus status = forced_win(game, path, depth_, false, true);
      result.proven = status == ForceStatus::PROVEN;
      if (result.proven) {
        if (!game.is_game_over())
          expand_frontier_node(game, depth_, edge_limit, result.edges);
        result.complete = true;
        result.reason = "all_reveals_verified";
      } else {
        result.reason = "candidate_mate_not_verified";
      }
    } catch (const SearchLimitExceeded &exc) {
      result.edges.clear();
      result.reason = "frontier_not_materialized";
      result.unknown_reason = exc.what();
    } catch (const ProofDagBuildAborted &exc) {
      result.edges.clear();
      result.reason = "frontier_not_materialized";
      result.unknown_reason = exc.what();
    }
    verify_reveal_state(game);

    stats_.elapsed_ms = limits_.elapsed_ms();
    result.memoized_states = memo_.size();
    result.stats = stats_;
    return result;
  }

  RevealVerifiedFrontierResult split_root(const Game &input,
                                          size_t edge_limit) {
    Game game = begin_search(input);

    RevealVerifiedFrontierResult result;
    result.attacker = attacker_;
    result.depth = depth_;
    result.player = game.current_player();
    result.winner = game.winner();
    result.waiting_noble = game.board.waiting_noble;
    result.waiting_return = game.board.waiting_return;
    result.kind = game.is_game_over()             ? "terminal"
                  : can_resolve_final_round(game) ? "final_round_summary"
                                                  : "state";
    if (game.is_game_over()) {
      result.complete = true;
      result.resolution =
          game.winner() == attacker_ ? "attacker_win" : "non_attacker_win";
      result.reason = "terminal_root";
    } else {
      try {
        std::vector<OrderedAction> actions = proof_ordered_actions(game);
        filter_probe_actions(game.current_player() == attacker_, actions);
        apply_order_hints(state_key(game, true).board_hash(),
                          game.current_player() == attacker_, actions);
        if (game.current_player() == attacker_)
          actions = forced_attacker_actions(game, actions, depth_, true);
        stats_.legal_moves += actions.size();

        const int current_player = game.current_player();
        const bool preserve_child_depth = can_resolve_final_round(game);
        for (const OrderedAction &ordered : actions) {
          const bool completed =
              for_each_proof_outcome(game, ordered, [&](int reveal_card) {
                check_limits();
                if (edge_limit && result.edges.size() >= edge_limit)
                  throw ProofDagBuildAborted("root split edge limit exceeded");
                const int next_depth =
                    preserve_child_depth
                        ? depth_
                        : child_depth(depth_, current_player, game);
                result.edges.push_back(RevealVerifiedFrontierEdge{
                    ordered.code, reveal_card, next_depth, game.clone_light()});
                return true;
              });
          if (!completed)
            throw ProofDagBuildAborted(
                "root split could not materialize a legal action");
        }
        result.complete = true;
        result.reason = result.edges.empty() ? "root_has_no_legal_edges"
                                             : "root_split_materialized";
      } catch (const SearchLimitExceeded &exc) {
        result.edges.clear();
        result.reason = "root_split_not_materialized";
        result.unknown_reason = exc.what();
      } catch (const ProofDagBuildAborted &exc) {
        result.edges.clear();
        result.reason = "root_split_not_materialized";
        result.unknown_reason = exc.what();
      }
    }
    verify_reveal_state(game);

    stats_.elapsed_ms = limits_.elapsed_ms();
    result.memoized_states = 0;
    result.stats = stats_;
    return result;
  }

private:
  ForceStatus search_root(Game &game, bool exact) {
    const unsigned jobs = csplendor::resolve_mate_jobs(jobs_);
    if (jobs > 1 &&
        depth_ >= csplendor::solver_internal::PARALLEL_MATE_MIN_DEPTH)
      return search_root_parallel(game, exact, jobs);
    DepthPath path(path_reserve_capacity(depth_));
    return forced_win(game, path, depth_, exact, true);
  }

  Game begin_search(const Game &input, bool clear_memo = true) {
    // The cap is fixed once per search (doc/mate_usage.md「探索のメモリ予算」).
    memo_cap_ = csplendor::resolve_max_memo_states(max_memo_states_);
    memo_.set_entry_limit(memo_cap_);
    exact_memo_.set_entry_limit(memo_cap_);
    line_proofs_.set_max_slots(memo_cap_);
    line_refutations_.set_max_slots(memo_cap_);
    // The blank table never outlives a search: its oracle moves depend on the
    // cards hidden at this root. Only the exact table is carried over.
    memo_.clear();
    if (clear_memo)
      exact_memo_.clear();
    line_proofs_.clear();
    line_refutations_.clear();
    line_hash_ = 0x9E3779B97F4A7C15ull;
    stats_ = RevealVerifiedSearchStats();
    limits_.reset();
    ++search_generation_;
    if (search_generation_ == 0) {
      // Generation zero is reserved for aggregate-initialized entries.
      memo_.clear();
      exact_memo_.clear();
      search_generation_ = 1;
    }

    Game game = input.clone_light();
    // Keep refill timing and level as blank slots. The defender may use any
    // initially hidden card of a blank level, which dominates every concrete
    // reveal sequence without enumerating deck permutations.
    game.blank_refill_mode = true;
    hidden_catalog_.remember_initial_position(game);
    reveal_state_.initialize(game, hidden_catalog_);
    // initialize() materializes the exact hash used by the sidecar. Preserve
    // that root so replay never pairs the cached sidecar with a stale cache.
    root_ = game.clone_light();
    root_reveal_state_ = reveal_state_;
    return game;
  }

  class ScopedBranchRollback {
  public:
    ScopedBranchRollback(Impl &owner, Game &game)
        : owner_(owner), game_(game), previous_board_(game.board),
          previous_state_(owner.reveal_state_),
          previous_blank_refill_(game.blank_refill_mode) {
      CSPLENDOR_PERF_INC(BoardSnapshotCopies);
    }

    ScopedBranchRollback(const ScopedBranchRollback &) = delete;
    ScopedBranchRollback &operator=(const ScopedBranchRollback &) = delete;

    ~ScopedBranchRollback() { restore(); }

    void mark_mutated() noexcept { mutated_ = true; }

    void restore() noexcept {
      if (!mutated_)
        return;
      game_.board = previous_board_;
      game_.blank_refill_mode = previous_blank_refill_;
      owner_.reveal_state_ = previous_state_;
      mutated_ = false;
      CSPLENDOR_PERF_INC(BoardRestores);
      CSPLENDOR_PERF_INC(SolverBoardRollbacks);
    }

  private:
    Impl &owner_;
    Game &game_;
    Board previous_board_;
    RevealSearchState previous_state_;
    bool previous_blank_refill_ = false;
    bool mutated_ = false;
  };

  class ScopedRevealStateRestore {
  public:
    explicit ScopedRevealStateRestore(Impl &owner)
        : owner_(owner), previous_(owner.reveal_state_) {}
    ScopedRevealStateRestore(const ScopedRevealStateRestore &) = delete;
    ScopedRevealStateRestore &
    operator=(const ScopedRevealStateRestore &) = delete;
    ~ScopedRevealStateRestore() { owner_.reveal_state_ = previous_; }

  private:
    Impl &owner_;
    RevealSearchState previous_;
  };

  template <typename Apply> bool apply_tracked(Game &game, Apply apply) {
    const RevealSearchState::TransitionObservation before =
        reveal_state_.observe_before(game.board);
    if (!apply())
      return false;
    reveal_state_.observe_after(before, game.board, hidden_catalog_);
    return true;
  }

  // Count visits even on early visitor cutoff or exception. The generated
  // list alone is NOT evidence that purchase-common work can be amortized.
  // The entire scope vanishes when instrumentation is disabled.
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
  class RefillVisitCounter {
  public:
    RefillVisitCounter(const Action &action, size_t generated) noexcept {
      purchase_ = action.type == PURCHASE;
      if (purchase_) {
        CSPLENDOR_PERF_INC(SolverVisiblePurchaseRefills);
        CSPLENDOR_PERF_ADD(SolverVisiblePurchaseGenerated, generated);
      }
    }
    void visit() noexcept {
      if (purchase_) {
        ++visited_;
        CSPLENDOR_PERF_INC(SolverVisiblePurchaseVisited);
      }
    }
    ~RefillVisitCounter() {
      if (purchase_) {
        if (visited_ == 0) CSPLENDOR_PERF_INC(SolverVisiblePurchaseVisited0);
        else if (visited_ == 1) CSPLENDOR_PERF_INC(SolverVisiblePurchaseVisited1);
        else if (visited_ <= 4) CSPLENDOR_PERF_INC(SolverVisiblePurchaseVisited2To4);
        else CSPLENDOR_PERF_INC(SolverVisiblePurchaseVisited5Plus);
      }
    }
  private:
    size_t visited_ = 0;
    bool purchase_ = false;
  };
#endif

  bool apply_action_tracked(Game &game, const Action &action) {
    return apply_tracked(game,
                         [&] { return game.apply_trusted(action, false); });
  }

  bool apply_action_code_tracked(Game &game, uint64_t code) {
    return apply_tracked(
        game, [&] { return game.apply_action_code_trusted(code, false); });
  }

  void verify_reveal_state(const Game &game) const noexcept {
#if defined(CSPLENDOR_REUSE_SEARCH_SCRATCH) && defined(CSPLENDOR_PERF_INSTRUMENTATION)
    // Diagnostic-only retained payload, including pointer slots but excluding
    // allocator bookkeeping. No memory is reserved from the mate depth limit.
    assert(scratch_.active() == 0);
    size_t payload = scratch_.frames().size() * sizeof(SearchScratchFrame) +
                     scratch_.frames().capacity() * sizeof(void *);
    for (const auto &frame : scratch_.frames()) {
      payload += frame->actions.capacity() * sizeof(OrderedAction) +
                 frame->reveal_cards.capacity() * sizeof(int);
      CSPLENDOR_PERF_MAX(SolverScratchActionCapacityMax, frame->actions.capacity());
      CSPLENDOR_PERF_MAX(SolverScratchRevealCapacityMax, frame->reveal_cards.capacity());
    }
    CSPLENDOR_PERF_MAX(SolverScratchFrameCountMax, scratch_.frames().size());
    CSPLENDOR_PERF_MAX(SolverScratchPayloadBytesMax, payload);
#endif
#ifdef CSPLENDOR_VERIFY_REVEAL_SEARCH_STATE
    reveal_state_.verify_or_abort(game.board, hidden_catalog_);
#else
    (void)game;
#endif
  }

  using StateKey = csplendor::solver_internal::RevealStateKey;
  using StateKeyHash = csplendor::solver_internal::RevealStateKeyHash;
  using DepthStateKey = csplendor::solver_internal::RevealDepthStateKey;
  using DepthStateKeyHash = csplendor::solver_internal::RevealDepthStateKeyHash;
  using ExactDepthStateKey =
      csplendor::solver_internal::RevealExactDepthStateKey;

  using DepthPath =
      csplendor::solver_internal::RecursionPath<DepthStateKey,
                                                DepthStateKeyHash>;

  using Entry = csplendor::solver_internal::RevealMemoEntry;
  using PersistentEntry = csplendor::solver_internal::RevealPersistentEntry;

  struct OrderedAction : ActionOrderKey, OracleActionMetadata {
    OrderedAction() = default;
    OrderedAction(int rank_value, int neg_points_value, uint64_t code_value) {
      rank = rank_value;
      neg_points = neg_points_value;
      code = code_value;
    }

    bool operator<(const OrderedAction &other) const {
      const ActionOrderKey &base = *this;
      const ActionOrderKey &other_base = other;
      if (base < other_base)
        return true;
      if (other_base < base)
        return false;
      return less_than(other);
    }
  };

  struct SearchScratchFrame {
    std::vector<OrderedAction> actions;
    std::array<std::vector<OrderedAction>, 4> groups;
    std::vector<int> reveal_cards;
    void clear() noexcept {
      actions.clear();
      for (auto &group : groups)
        group.clear();
      reveal_cards.clear();
    }
  };
#ifdef CSPLENDOR_REUSE_SEARCH_SCRATCH
  using SearchScratch =
      csplendor::solver_internal::RecursionScratch<SearchScratchFrame>;
  SearchScratch scratch_;
#endif

  // ---- Parallel search (doc/mate_usage.md「並列の詰み探索」) ----

  using SharedMemo = csplendor::solver_internal::RevealSharedMemoTable;
  using SharedExactMemo = csplendor::solver_internal::RevealSharedExactMemoTable;
  struct SharedTables {
    csplendor::solver_internal::ConcurrentTableGrowth growth;
    SharedMemo blank;
    SharedExactMemo exact;
    // The decided root and level-1 entries (written under the scheduler's
    // lock), stored again after the search: a flush may have removed them,
    // and the principal line starts there.
    std::vector<std::pair<ExactDepthStateKey, PersistentEntry>> split_exact;
    std::vector<std::pair<DepthStateKey, Entry>> split_blank;
    explicit SharedTables(size_t max_entries)
        : blank(max_entries, &growth), exact(max_entries, &growth) {}
  };
  // A node of the split, enough to resume the serial search there: the
  // position, the reveal state, the line hash and the ancestors on the path.
  struct SplitNode {
    Game game{0};
    RevealSearchState reveal_state;
    uint64_t line_hash = 0;
    DepthPath path;
    int depth = 0;
    bool exact = false;
    bool is_root = false; // the search root (not every node with no path)
  };
  using SplitNodeExpansion =
      csplendor::solver_internal::SplitExpansion<OrderedAction, DepthStateKey>;
  // Each line table of a worker thread: 2^17 16-byte slots (2 MiB).
  static constexpr size_t PARALLEL_LINE_TABLE_SLOTS = size_t{1} << 17;

  class SplitWorker {
  public:
    using Node = SplitNode;
    using Move = OrderedAction;
    using Key = DepthStateKey;
    explicit SplitWorker(Impl &impl) : impl_(&impl) {}
    void expand(const Node &node, SplitNodeExpansion &out) {
      impl_->split_expand(node, out);
    }
    Node child(const Node &node, const SplitNodeExpansion &expansion,
               size_t branch, int outcome) {
      return impl_->split_child(node, expansion, branch, outcome);
    }
    ForceStatus search(const Node &node, const SplitNodeExpansion &expansion,
                       size_t branch, int outcome) {
      return impl_->split_search(node, expansion, branch, outcome);
    }
    void store(const SplitNodeExpansion &expansion, ForceStatus status,
               size_t branch, int outcome) {
      impl_->split_store(expansion, status, branch, outcome);
    }
    void set_cancellation_token(
        std::shared_ptr<RevealSearchCancellationToken> token) {
      impl_->limits_.set_cancellation_token(std::move(token));
    }
    void attach() { impl_->shared_->growth.attach(); }
    void detach() { impl_->shared_->growth.detach(); }

  private:
    Impl *impl_;
  };

  // Records the shared table's size, then detaches this thread and frees the
  // tables of a parallel search.
  void release_shared_tables() {
    if (!shared_tables_)
      return;
    parallel_memoized_states_ = exact_reveal_search_
                                    ? shared_tables_->exact.size()
                                    : shared_tables_->blank.size();
    shared_ = nullptr;
    shared_tables_.reset();
  }

  // The workers are copies of this search after begin_search() (same root,
  // hidden catalog, limits and clock) without its tables, each with its own
  // line tables and statistics, over one pair of shared tables.
  ForceStatus search_root_parallel(Game &game, bool exact, unsigned jobs) {
    parallel_jobs_ = jobs;
    shared_ = nullptr;
    shared_tables_ = std::make_shared<SharedTables>(memo_cap_);
    std::vector<std::unique_ptr<Impl>> workers;
    {
      // The tables this solver may carry (session cache, near-mate bounds)
      // stay here.
      Memo memo = std::move(memo_);
      ExactMemo exact_memo = std::move(exact_memo_);
      auto prob_memo = std::move(prob_memo_);
      prob_memo_.clear();
      for (unsigned k = 0; k < jobs; ++k)
        workers.push_back(std::make_unique<Impl>(*this));
      memo_ = std::move(memo);
      exact_memo_ = std::move(exact_memo);
      prob_memo_ = std::move(prob_memo);
    }
    std::atomic<uint64_t> spent_nodes{0};
    std::vector<SplitWorker> adapters;
    std::vector<SplitWorker *> handles;
    adapters.reserve(jobs);
    for (auto &worker : workers) {
      worker->shared_ = shared_tables_.get();
      worker->split_worker_ = true;
      worker->stats_ = RevealVerifiedSearchStats();
      const size_t line_slots = std::min(memo_cap_, PARALLEL_LINE_TABLE_SLOTS);
      worker->line_proofs_.set_max_slots(line_slots);
      worker->line_refutations_.set_max_slots(line_slots);
      worker->limits_.share_node_budget(&spent_nodes);
      adapters.emplace_back(*worker);
    }
    for (SplitWorker &adapter : adapters)
      handles.push_back(&adapter);

    SplitNode root;
    root.is_root = true;
    root.game = game.clone_light();
    root.game.board.hash(); // read by several threads: cache it now
    root.reveal_state = reveal_state_;
    root.line_hash = line_hash_;
    root.path = DepthPath(path_reserve_capacity(depth_));
    root.depth = depth_;
    root.exact = exact;
    csplendor::solver_internal::ParallelMateSearch<SplitWorker> search;
    typename decltype(search)::Result result;
    try {
      result = search.run(handles, root, limits_.cancellation_token());
    } catch (...) {
      shared_tables_.reset(); // a failure other than a search limit
      throw;
    }
    stats_ = RevealVerifiedSearchStats();
    for (const auto &worker : workers)
      add_search_stats(stats_, worker->stats_);
    stats_.memo_flushes +=
        shared_tables_->exact.flushes() + shared_tables_->blank.flushes();
    // This thread reads the shared tables until solve() ends, alone: it takes
    // no safepoint (check_limits), so nothing grows or flushes them now, and
    // the split layers' entries are put back beyond the entry limit.
    shared_ = shared_tables_.get();
    for (const auto &[key, entry] : shared_->split_exact)
      shared_->exact.insert(key, entry, true);
    for (const auto &[key, entry] : shared_->split_blank)
      shared_->blank.insert(key, entry, true);
    if (!result.decided)
      throw SearchLimitExceeded(result.unknown_reason);
    return result.status;
  }

  // Applies one edge of a split node to `game` (at the node, with this
  // worker's reveal state and line hash at the node) as the serial search
  // visits it; `depth` and `exact` become the child's.
  bool apply_split_edge(Game &game, const SplitNodeExpansion::Branch &branch,
                        int outcome, int &depth, bool &exact) {
    const OrderedAction &ordered = branch.move;
    const int mover = game.current_player();
    if (mover == attacker_)
      line_hash_ = mix_line_hash(line_hash_, ordered.code);
    const Action action = Action::unpack(ordered.code);
    bool applied = false;
    if (outcome == csplendor::solver_internal::SPLIT_BLANK) {
      ++stats_.blank_cut_attempts;
      game.blank_refill_mode = true;
      exact = false;
      applied = apply_action_tracked(game, action);
    } else {
      const int reveal = branch.outcomes[static_cast<size_t>(outcome)];
      if (!is_replayable(ordered)) {
        applied = apply_tracked(game,
                                [&] { return apply_oracle_action(game, ordered); });
      } else if (action.type == RESERVE_DECK) {
        applied = apply_deck_reserve_outcome(game, action, reveal);
        stats_.deck_reserve_branches += applied;
      } else if (reveal >= 0) {
        applied = apply_visible_refill_outcome(
            game, action, visible_refill_level(action),
            visible_refill_slot(game.board, action), reveal);
      } else {
        applied = apply_action_tracked(game, action);
      }
    }
    depth = child_depth(depth, mover, game);
    return applied;
  }

  void resume_split_node(const SplitNode &node) {
    reveal_state_ = node.reveal_state;
    line_hash_ = node.line_hash;
  }

  // The serial search's node up to its moves, then every move with the
  // outcomes it would visit (none searched).
  void split_expand(const SplitNode &node, SplitNodeExpansion &out) {
    out = SplitNodeExpansion();
    Game game = node.game.clone_light();
    DepthPath path = node.path;
    resume_split_node(node);
    check_limits();
    ++stats_.nodes;
    StateKey state;
    bool last_move = false;
    const auto open = [&](auto &table) {
      if (decide_before_moves(game, path, node.depth, node.exact, node.is_root,
                              table, state, last_move, out.status)) {
        out.decided = true;
        return;
      }
      std::vector<OrderedAction> actions;
      fill_node_moves(game, node.is_root, node.depth, node.exact, state,
                      last_move, actions);
      if (actions.empty()) {
        using MemoEntry = typename std::decay_t<decltype(table)>::mapped_type;
        ++stats_.terminal_nodes;
        store_entry(table, {state, node.depth},
                    MemoEntry{ForceStatus::REFUTED, 0, -1, false, 0});
        out.decided = true;
        out.status = ForceStatus::REFUTED;
        return;
      }
      out.key = DepthStateKey{state, node.depth};
      out.or_node = game.current_player() == attacker_;
      for (const OrderedAction &ordered : actions) {
        SplitNodeExpansion::Branch branch;
        branch.move = ordered;
        const auto record = [&](int reveal) {
          branch.outcomes.push_back(reveal);
          return true;
        };
        const auto blank = [&](Game &, const Action &) {
          branch.blank = true;
          return false;
        };
        branch.complete =
            node.exact ? for_each_proof_outcome(game, ordered, record, blank)
                       : for_each_search_outcome(game, ordered, record);
        out.branches.push_back(std::move(branch));
      }
    };
    if (node.exact)
      open(shared_->exact);
    else
      open(shared_->blank);
  }

  SplitNode split_child(const SplitNode &node,
                        const SplitNodeExpansion &expansion, size_t branch,
                        int outcome) {
    SplitNode child;
    child.game = node.game.clone_light();
    child.path = node.path;
    child.path.push(expansion.key);
    resume_split_node(node);
    child.depth = node.depth;
    child.exact = node.exact;
    if (!apply_split_edge(child.game, expansion.branches[branch], outcome,
                          child.depth, child.exact))
      throw std::logic_error("parallel mate search could not replay a move");
    child.game.board.hash(); // read by several threads: cache it now
    child.reveal_state = reveal_state_;
    child.line_hash = line_hash_;
    return child;
  }

  ForceStatus split_search(const SplitNode &node,
                           const SplitNodeExpansion &expansion, size_t branch,
                           int outcome) {
    Game game = node.game.clone_light();
    DepthPath path = node.path;
    resume_split_node(node);
    ScopedPathEntry<DepthPath> path_entry(path, expansion.key);
    int depth = node.depth;
    bool exact = node.exact;
    if (!apply_split_edge(game, expansion.branches[branch], outcome, depth,
                          exact))
      throw std::logic_error("parallel mate search could not replay a move");
    const ForceStatus status = forced_win(game, path, depth, exact, false);
    if (outcome == csplendor::solver_internal::SPLIT_BLANK)
      stats_.blank_cut_proofs += status == ForceStatus::PROVEN;
    return status;
  }

  // The entry of a decided split node, as the serial search stores it.
  void split_store(const SplitNodeExpansion &expansion, ForceStatus status,
                   size_t branch, int outcome) {
    const auto &chosen = expansion.branches[branch];
    const int reveal = chosen.outcomes[static_cast<size_t>(outcome)];
    const size_t count = expansion.branches.size();
    const bool replayable = is_replayable(chosen.move);
    // Beyond the entry limit: a full table awaiting its flush would drop it.
    if (exact_reveal_search_) {
      const ExactDepthStateKey key{expansion.key.state, expansion.key.depth()};
      const PersistentEntry entry{status, chosen.move.code, reveal, true, count,
                                  replayable};
      shared_->exact.insert(key, entry, true);
      shared_->split_exact.emplace_back(key, entry);
    } else {
      const Entry entry{status, chosen.move.code, reveal, true, count,
                        replayable};
      shared_->blank.insert(expansion.key, entry, true);
      shared_->split_blank.emplace_back(expansion.key, entry);
    }
  }

  int attacker_ = 0;
  int depth_ = 0;
  uint64_t max_nodes_ = 0;
  unsigned jobs_ = 1; // 0 = csplendor::default_mate_jobs()
  unsigned parallel_jobs_ = 1; // the threads of the last solve()
  size_t parallel_memoized_states_ = 0;
  // The parallel search's tables (owned here, shared with the workers) and
  // the tables forced_win() and principal_line() use while set.
  std::shared_ptr<SharedTables> shared_tables_;
  SharedTables *shared_ = nullptr;
  // A worker thread of a parallel search (takes safepoints).
  bool split_worker_ = false;
  size_t max_cache_states_ = 0;
  size_t max_memo_states_ = 0; // 0 = from the memory budget
  size_t memo_cap_ = 0;        // resolved at begin_search()
  SearchLimit limits_;
  RevealVerifiedSearchStats stats_;
  // Open-addressing tables (src/solver_flat_table.h): the blank table is
  // discarded after every search, the exact table may outlive a session's
  // searches. Both flush at memo_cap_ (store_entry).
  using Memo = csplendor::solver_internal::RevealMemoTable;
  using ExactMemo = csplendor::solver_internal::RevealExactMemoTable;
  Memo memo_;
  ExactMemo exact_memo_;
  uint64_t search_generation_ = 0;
  uint64_t cache_touch_counter_ = 0;
  Game root_{0};
  HiddenOutcomeCatalog hidden_catalog_;
  RevealSearchState reveal_state_;
  RevealSearchState root_reveal_state_;
  std::vector<uint64_t> preferred_attacker_actions_;
  std::shared_ptr<const PositionOrderHints> order_hints_;
  int hint_restrict_top_k_ = 0;
  // Proof transplantation across AND siblings (the reveals of one action, the
  // defender's replies): the attacker move that proved an OR node is kept
  // under the hash of the attacker's own move sequence leading there (reveals
  // and defender moves excluded) and tried first at every OR node reached by
  // the same attacker line; the defender move that refuted an AND node is
  // kept the same way. Ordering only: proofs and refutations stay exact.
  bool line_transplant_ = true;
  // near_mate(): evaluate only this root action (UINT64_MAX = all).
  uint64_t near_required_root_ = UINT64_MAX;
  // No-take probe: the attacker never takes tokens, so the bank never matters
  // to the attacker; then a defender purchase paid with as few gold as
  // possible dominates the other payment patterns of the same card (gold kept
  // in hand substitutes any colour, colours returned to the bank are at least
  // as available to the defender as gold would be). Proofs found this way are
  // sound; a failure proves nothing.
  bool no_take_probe_ = false;
  // Bounded (src/solver_line_table.h); the cap follows memo_cap_.
  using LineTable = csplendor::solver_internal::LineTable;
  LineTable line_proofs_;
  LineTable line_refutations_;
  struct ProbBounds { float lo = 0.0f; float hi = 1.0f; };
  std::unordered_map<DepthStateKey, ProbBounds, DepthStateKeyHash> prob_memo_;
  uint64_t line_hash_ = 0x9E3779B97F4A7C15ull;
  bool include_proof_dag_ = false;
  RevealProofDagBuilder proof_builder_;
  uint64_t required_root_action_ = UINT64_MAX;
  bool strict_preferred_attacker_actions_ = false;
  size_t strict_preferred_attacker_prefix_ = 0;
  bool exhaustive_attacker_actions_ = false;
  bool exact_reveal_search_ = false;
  std::unordered_map<DepthStateKey, size_t, DepthStateKeyHash> proof_node_ids_;
  std::unordered_map<DepthStateKey, size_t, DepthStateKeyHash>
      proof_terminal_node_ids_;
  static constexpr size_t ATTACKER_TAKE_LIMIT = 6;
  static constexpr size_t ATTACKER_RESERVE_LIMIT = 3;

  // A defender's replies generated group by group in the order the full list
  // visits them (doc/mate_usage.md「守り側の応手の遅延生成」): group 0 the
  // purchases (with the blank search's oracle purchases), 1 the visible
  // reserves (with oracle reserves), 2 the token takes, 3 the deck reserves;
  // the rank of ordered_action(). Each group is sorted as the full list sorts
  // it, so the concatenation is the full ordered list, and a refutation found
  // in an early group saves generating the later ones (the takes with their
  // token returns are the bulk of a defender's moves).
  class LazyReplies {
  public:
    static constexpr int GROUPS = 4;
    // Takes (at most 665 with ten tokens) and visible reserves (at most 15)
    // plus this many purchases stay below MAX_MOVES, so the ordinary
    // generator would not have capped the full list.
    static constexpr size_t MAX_LAZY_PURCHASES = MAX_MOVES - 665 - 15;

    LazyReplies(Impl &impl, const Game &game, bool exact,
                std::array<std::vector<OrderedAction>, GROUPS> &groups)
        : impl_(impl), game_(game), exact_(exact), groups_(groups) {
      for (auto &group : groups_)
        group.clear();
    }

    // Forgets the generated groups (the eager path generates everything).
    void discard() {
      impl_.stats_.legal_moves -= total();
      for (auto &group : groups_)
        group.clear();
      generated_ = {false, false, false, false};
    }

    bool exact() const noexcept { return exact_; }

    std::vector<OrderedAction> &group(int index) {
      if (!generated_[index]) {
        impl_.fill_reply_group(game_, exact_, index, groups_[index]);
        impl_.stats_.legal_moves += groups_[index].size();
        generated_[index] = true;
      }
      return groups_[index];
    }

    bool all_generated() const noexcept {
      return generated_[0] && generated_[1] && generated_[2] && generated_[3];
    }

    size_t total() const noexcept {
      size_t count = 0;
      for (const auto &group : groups_)
        count += group.size();
      return count;
    }

    // Whether the full list holds a move of this group; the takes and the
    // deck reserves are decided from the board without generating them.
    bool nonempty(int index) {
      if (generated_[index])
        return !groups_[index].empty();
      const Board &board = game_.board;
      if (index == 2) {
        for (int color = 0; color < 5; ++color)
          if (board.bank[color] > 0)
            return true;
        return false;
      }
      if (index == 3) {
        if (!board.players[board.current_player].can_reserve())
          return false;
        for (int level = 0; level < 3; ++level)
          if (!board.decks[level].empty())
            return true;
        return false;
      }
      return !group(index).empty();
    }

    // The full list's first action with `code` (0: an oracle action, which
    // has no code), or nullptr when it is not legal here.
    const OrderedAction *find(uint64_t code) {
      int first = 0;
      int last = GROUPS - 1;
      if (code != 0)
        first = last = rank_group(ordered_action(Action::unpack(code), code));
      for (int index = first; index <= last; ++index) {
        for (const OrderedAction &ordered : group(index))
          if (ordered.code == code)
            return &ordered;
      }
      return nullptr;
    }

    // Whether `action` is the full list's first element.
    bool is_first_overall(const OrderedAction *action) {
      if (action == nullptr)
        return false;
      for (int index = 0; index < GROUPS; ++index) {
        if (!nonempty(index))
          continue;
        return &group(index).front() == action;
      }
      return false;
    }

    // Whether the full list has at least two moves.
    bool at_least_two() {
      size_t count = 0;
      for (int index = 0; index < GROUPS && count < 2; ++index) {
        if (generated_[index] || index < 2)
          count += group(index).size();
        else if (nonempty(index))
          count += 1; // at least one; exact size only if it decides
      }
      for (int index = 2; index < GROUPS && count < 2; ++index)
        if (!generated_[index] && nonempty(index))
          count += group(index).size() - 1;
      return count >= 2;
    }

  private:
    static int rank_group(const OrderedAction &ordered) noexcept {
      return ordered.rank == 9 ? 3 : ordered.rank;
    }

    Impl &impl_;
    const Game &game_;
    bool exact_ = false;
    std::array<std::vector<OrderedAction>, GROUPS> &groups_;
    std::array<bool, GROUPS> generated_ = {false, false, false, false};
  };

  // One group of a defender's replies (see LazyReplies), sorted and filtered
  // as the full list would be.
  void fill_reply_group(const Game &game, bool exact, int index,
                        std::vector<OrderedAction> &out) {
    out.clear();
    auto push = [&](uint64_t code) {
      out.push_back(ordered_action(Action::unpack(code), code));
      return true;
    };
    const Board &board = game.board;
    switch (index) {
    case 0:
      MoveGenerator::emit_purchase_codes(board, game.simple_payment_mode, push);
      if (!exact)
        add_oracle_purchases(game, out);
      break;
    case 1:
      MoveGenerator::emit_reserve_visible_codes(board, push);
      if (!exact)
        add_oracle_reserves(game, out);
      break;
    case 2:
      MoveGenerator::emit_take_codes(board, push);
      break;
    default:
      MoveGenerator::emit_reserve_deck_codes(board, push);
      break;
    }
    std::sort(out.begin(), out.end());
    filter_probe_actions(false, out);
  }

  // The size of the full ordered reply list of a defender node whose entry
  // deferred it (LazyReplies); the oracle counters are left as the search
  // left them.
  size_t full_reply_count(const Game &game, bool exact) {
    const RevealVerifiedSearchStats saved_stats = stats_;
    std::vector<OrderedAction> all;
    fill_ordered_actions(game, all, exact);
    stats_ = saved_stats;
    return all.size();
  }

  static size_t path_reserve_capacity(int remaining_depth) noexcept {
    const size_t depth = static_cast<size_t>(std::max(remaining_depth, 1));
    return depth * 4 + 4;
  }

  // `is_root`: the node is the search root (doc/mate_usage.md「攻め側の手の
  // 固定」); the line, the proof DAG and the frontier search other nodes
  // again from an empty path.
  ForceStatus forced_win(Game &game, DepthPath &path, int depth,
                         bool exact_refinement, bool is_root) {
    if (shared_ != nullptr)
      return exact_refinement
                 ? forced_win_with_memo(game, path, depth, true, is_root,
                                        shared_->exact)
                 : forced_win_with_memo(game, path, depth, false, is_root,
                                        shared_->blank);
    if (exact_refinement)
      return forced_win_with_memo(game, path, depth, true, is_root,
                                  exact_memo_);
    return forced_win_with_memo(game, path, depth, false, is_root, memo_);
  }

  // The exact table of this search: the shared one in a parallel search.
  const PersistentEntry *find_exact(const ExactDepthStateKey &key) const {
    return shared_ != nullptr ? shared_->exact.find(key) : exact_memo_.find(key);
  }

  // The checks of a node before its moves: terminal, out of depth, the
  // final-round rules, the table, the path (a repetition is unknown) and the
  // cuts. True when they decide the node (`decided`); otherwise `state` is the
  // node's key and `last_move` whether only winning last moves are generated.
  template <typename MemoType>
  bool decide_before_moves(Game &game, const DepthPath &path, int depth,
                           bool exact_refinement, bool is_root, MemoType &memo,
                           StateKey &state, bool &last_move,
                           ForceStatus &decided) {
    const TerminalResult terminal{game.is_game_over(), game.winner(),
                                  "game_over"};
    if (terminal.terminal) {
      ++stats_.terminal_nodes;
      decided = terminal.winner == attacker_ ? ForceStatus::PROVEN
                                             : ForceStatus::REFUTED;
      return true;
    }
    if (game.current_player() == attacker_ && depth <= 0) {
      decided = ForceStatus::REFUTED;
      return true;
    }
    // Final-round nodes decided by the direct rule skip the hash and the
    // table (doc/mate_usage.md「最終ラウンドの直接判定の前置き」): the rule
    // costs a few comparisons, an entry costs more than deciding again. The
    // final-round rules look at every move, so a node whose attacker moves
    // are fixed is expanded as usual.
    const bool final_round_rules =
        can_resolve_final_round(game) &&
        !attacker_moves_fixed(game, depth, is_root);
    if (final_round_rules) {
      ForceStatus direct = ForceStatus::UNKNOWN;
      if (resolve_final_round_direct(game, direct, exact_refinement)) {
        ++stats_.final_round_direct_resolutions;
        stats_.final_round_score_prunes += direct == ForceStatus::PROVEN;
        decided = direct;
        return true;
      }
    }

    state = state_key(game, exact_refinement);
    const DepthStateKey path_key{state, depth};
    using MemoKey = typename MemoType::key_type;
    using MemoEntry = typename MemoType::mapped_type;
    const MemoKey key{state, depth};
    CSPLENDOR_PERF_TT_PROBE_SCOPE(tt_probe);
    auto *hit = memo.find(key);
    CSPLENDOR_PERF_TT_PROBE_FINISH(tt_probe);
    if (hit != nullptr) {
      CSPLENDOR_PERF_INC(SolverTtHits);
      ++stats_.memo_hits;
      if constexpr (MemoEntry::tracks_persistence && !MemoType::concurrent) {
        if (hit->generation() != search_generation_)
          ++stats_.persistent_memo_hits;
        hit->set_generation(search_generation_);
        hit->set_last_touched(++cache_touch_counter_);
      }
      decided = hit->status();
      return true;
    }
    if (path.contains(path_key)) {
      ++stats_.terminal_nodes;
      decided = ForceStatus::UNKNOWN;
      return true;
    }
    if (final_round_rules) {
      const MemoEntry resolved =
          resolve_final_round<MemoEntry>(game, exact_refinement);
      store_entry(memo, key, resolved);
      decided = resolved.status();
      return true;
    }
    last_move = last_move_cut_applies(game, attacker_, depth);
    if (last_move && !can_win_this_turn(game.board)) {
      ++stats_.terminal_nodes;
      store_entry(memo, key, MemoEntry{ForceStatus::REFUTED, 0, -1, false, 0});
      decided = ForceStatus::REFUTED;
      return true;
    }
    if (reach_cut_applies(game, attacker_, depth)) {
      CardList oracle_now;
      HiddenCards hidden;
      collect_hidden_cards(game, exact_refinement, oracle_now, hidden);
      if (!attacker_may_reach_win_in_two_moves(game.board, attacker_, hidden)) {
        ++stats_.reach_cut_refutations;
        ++stats_.terminal_nodes;
        store_entry(memo, key, MemoEntry{ForceStatus::REFUTED, 0, -1, false, 0});
        decided = ForceStatus::REFUTED;
        return true;
      }
    }
    if (last_reply_cut_applies(game, depth)) {
      ++stats_.last_reply_cut_attempts;
      if (attacker_wins_after_any_reply(game, exact_refinement)) {
        ++stats_.last_reply_cut_proofs;
        store_entry(memo, key, MemoEntry{ForceStatus::PROVEN, 0, -1, false, 0});
        decided = ForceStatus::PROVEN;
        return true;
      }
    }
    return false;
  }

  // A node's moves in visiting order, all generated at once (the eager path;
  // the lazy path of a defender yields the same order group by group).
  void fill_node_moves(const Game &game, bool is_root, int depth,
                       bool exact_refinement, const StateKey &state,
                       bool last_move, std::vector<OrderedAction> &actions) {
    const bool attacker_node = game.current_player() == attacker_;
    if (last_move)
      fill_winning_last_moves(game, actions);
    else
      fill_ordered_actions(game, actions, exact_refinement);
    CSPLENDOR_PERF_INC(SolverTemporaryVectorAllocations);
    filter_probe_actions(attacker_node, actions);
    apply_order_hints(state.board_hash(), attacker_node, actions);
    if (exact_refinement)
      prefer_iterative_action(state, depth, game.current_player(), actions);
    prefer_line_move(attacker_node, actions);
    if (attacker_node) {
#ifdef CSPLENDOR_REUSE_SEARCH_SCRATCH
      // The exhaustive path only reordered a copy. Keep this frame's
      // capacity; constrained/filtering paths retain the existing selection
      // algorithm.
      if (exhaustive_attacker_actions_ &&
          !strict_preferred_attacker_actions_ &&
          strict_preferred_attacker_prefix_ == 0 &&
          !(is_root && required_root_action_ != UINT64_MAX))
        prefer_candidate_action(actions, depth);
      else
#endif
        actions = forced_attacker_actions(game, actions, depth, is_root);
    }
    stats_.legal_moves += actions.size();
  }

  template <typename MemoType>
  ForceStatus forced_win_with_memo(Game &game, DepthPath &path, int depth,
                                   bool exact_refinement, bool is_root,
                                   MemoType &memo) {
    check_limits();
    ++stats_.nodes;

    StateKey state;
    bool last_move = false;
    ForceStatus early = ForceStatus::UNKNOWN;
    if (decide_before_moves(game, path, depth, exact_refinement, is_root, memo,
                            state, last_move, early))
      return early;
    const DepthStateKey path_key{state, depth};
    using MemoKey = typename MemoType::key_type;
    using MemoEntry = typename MemoType::mapped_type;
    const MemoKey key{state, depth};

#ifdef CSPLENDOR_REUSE_SEARCH_SCRATCH
    SearchScratch::Lease scratch_lease(scratch_);
    SearchScratchFrame &frame = scratch_lease.get();
#else
    SearchScratchFrame frame;
#endif
    auto &actions = frame.actions;
    const int current_player = game.current_player();
    const bool attacker_node = current_player == attacker_;
    // Defender replies come group by group (doc/mate_usage.md「守り側の応手の
    // 遅延生成」); `front` holds the remembered replies tried first.
    LazyReplies replies(*this, game, exact_refinement, frame.groups);
    std::array<const OrderedAction *, 2> front = {nullptr, nullptr};
    const bool lazy = !attacker_node && lazy_replies_apply(game) &&
                      prefer_remembered_replies(replies, state, depth, front);
    if (!lazy) {
      fill_node_moves(game, is_root, depth, exact_refinement, state, last_move,
                      actions);
      if (actions.empty()) {
        ++stats_.terminal_nodes;
        store_entry(memo, key, MemoEntry{ForceStatus::REFUTED, 0, -1, false, 0});
        return ForceStatus::REFUTED;
      }
    }

    ScopedPathEntry<DepthPath> path_entry(path, path_key);
    bool has_unknown = false;
    MemoEntry representative;
    // The entry's action count is the full list's size: known now in the
    // eager path, after the last group in the lazy path, and resolved by the
    // principal line when a reply refutes before the last group is generated.
    const auto decided_entry = [&](ForceStatus status,
                                   const OrderedAction &ordered, int reveal) {
      MemoEntry entry{status, ordered.code, reveal, true,
                      lazy ? (replies.all_generated() ? replies.total() : 0)
                           : actions.size(),
                      is_replayable(ordered)};
      if (lazy && !replies.all_generated())
        entry.defer_action_count();
      return entry;
    };
    ForceStatus decided = ForceStatus::UNKNOWN;
    // Visits one action; true when it decides the node (`decided` is set).
    const auto visit = [&](const OrderedAction &ordered) {
      bool action_unknown = false;
      bool action_refuted = false;
      int representative_reveal = -1;
      bool has_representative_reveal = false;
      const auto visit_outcome = [&](int reveal_card) {
        const int next_depth = child_depth(depth, current_player, game);
        const ForceStatus child = forced_win_with_memo(
            game, path, next_depth, exact_refinement, false, memo);
        if (!has_representative_reveal) {
          representative_reveal = reveal_card;
          has_representative_reveal = true;
        }
        if (child == ForceStatus::REFUTED) {
          // A defender's refutation is represented by the refuting reveal.
          if (!attacker_node)
            representative_reveal = reveal_card;
          action_refuted = true;
          return false;
        }
        action_unknown = action_unknown || child == ForceStatus::UNKNOWN;
        return true;
      };
      // Blank dominance cut (doc/mate_usage.md): once the first concrete
      // reveal of a refill is proven, one blank search covers the rest.
      const auto blank_cut = [&](Game &blank, const Action &action) {
        ++stats_.blank_cut_attempts;
        blank.blank_refill_mode = true;
        if (!apply_action_tracked(blank, action))
          return false;
        const int next_depth = child_depth(depth, current_player, blank);
        const bool proven = forced_win(blank, path, next_depth, false, false) ==
                            ForceStatus::PROVEN;
        stats_.blank_cut_proofs += proven;
        return proven;
      };
      const uint64_t line_before = line_hash_;
      if (attacker_node)
        line_hash_ = mix_line_hash(line_before, ordered.code);
      const bool completed =
          exact_refinement
              ? for_each_proof_outcome(game, ordered, visit_outcome, blank_cut)
              : for_each_search_outcome(game, ordered, visit_outcome);
      line_hash_ = line_before;
      // A move none of whose outcomes could be materialized is unknown (not
      // vacuously proven), as in the parallel search.
      if ((!completed || !has_representative_reveal) && !action_refuted)
        action_unknown = true;

      if (!representative.has_action()) {
        representative = MemoEntry{ForceStatus::UNKNOWN, ordered.code,
                                   representative_reveal, true, 0,
                                   is_replayable(ordered)};
      }
      if (attacker_node && !action_refuted && !action_unknown) {
        if (line_transplant_)
          line_proofs_.put(line_hash_, ordered.code);
        store_entry(memo, key, decided_entry(ForceStatus::PROVEN, ordered,
                                             representative_reveal));
        decided = ForceStatus::PROVEN;
        return true;
      }
      if (!attacker_node && action_refuted) {
        if (line_transplant_)
          line_refutations_.put(line_hash_, ordered.code);
        store_entry(memo, key, decided_entry(ForceStatus::REFUTED, ordered,
                                             representative_reveal));
        decided = ForceStatus::REFUTED;
        return true;
      }
      has_unknown = has_unknown || action_unknown;
      return false;
    };

    if (lazy) {
      for (const OrderedAction *preferred : front)
        if (preferred != nullptr && visit(*preferred))
          return decided;
      for (int group = 0; group < LazyReplies::GROUPS; ++group) {
        for (const OrderedAction &ordered : replies.group(group)) {
          if (&ordered == front[0] || &ordered == front[1])
            continue;
          if (visit(ordered))
            return decided;
        }
      }
    } else {
      for (const OrderedAction &ordered : actions)
        if (visit(ordered))
          return decided;
    }

    if (has_unknown)
      return ForceStatus::UNKNOWN;
    const ForceStatus status =
        attacker_node ? ForceStatus::REFUTED : ForceStatus::PROVEN;
    representative.set_status(status);
    representative.set_action_count(lazy ? replies.total() : actions.size());
    store_entry(memo, key, representative);
    return status;
  }

  // Defender nodes whose replies are generated group by group: no pending
  // decision, no external order hints (they reorder the whole list), and the
  // ordinary generator's MAX_MOVES cap out of reach (at most ten tokens; the
  // purchase count is checked once generated).
  bool lazy_replies_apply(const Game &game) const {
    const Board &board = game.board;
    return !board.waiting_noble && !board.waiting_return && !order_hints_ &&
           board.players[board.current_player].total_gems() <=
               Board::MAX_TOKENS;
  }

  // The replies the eager path would rotate to the front, in visiting order:
  // the line-transplant refutation, then the shallower exact entry's
  // refutation (prefer_line_move after prefer_iterative_action). False when
  // the lazy path must not be used (the defender has no move at all, or so
  // many purchases that the ordinary generator could hit its cap).
  bool prefer_remembered_replies(LazyReplies &replies, const StateKey &state,
                                 int depth,
                                 std::array<const OrderedAction *, 2> &front) {
    if (replies.group(0).size() > LazyReplies::MAX_LAZY_PURCHASES ||
        (!replies.nonempty(0) && !replies.nonempty(1) &&
         !replies.nonempty(2) && !replies.nonempty(3))) {
      replies.discard(); // the cap may apply, or PASS is the only move
      return false;
    }
    const OrderedAction *iterative = nullptr;
    if (replies.exact() && depth > 0) {
      for (int cached_depth = depth - 1;
           cached_depth >= 0 && iterative == nullptr; --cached_depth) {
        CSPLENDOR_PERF_TT_PROBE_SCOPE(iterative_memo_probe);
        const PersistentEntry *cached =
            find_exact(ExactDepthStateKey{state, cached_depth});
        CSPLENDOR_PERF_TT_PROBE_FINISH(iterative_memo_probe);
        if (cached != nullptr)
          CSPLENDOR_PERF_INC(SolverTtHits);
        if (cached == nullptr || !cached->has_action() ||
            cached->status() != ForceStatus::REFUTED)
          continue;
        iterative = replies.find(cached->action_code());
      }
      if (iterative != nullptr && replies.at_least_two())
        ++stats_.iterative_order_hits;
    }
    const OrderedAction *line = nullptr;
    if (line_transplant_) {
      const auto *slot =
          line_refutations_.find(line_hash_);
      if (slot != nullptr)
        line = replies.find(slot->code);
      const bool already_first = iterative != nullptr
                                     ? line == iterative
                                     : replies.is_first_overall(line);
      if (line != nullptr && !already_first && replies.at_least_two())
        ++stats_.line_order_hits;
    }
    front[0] = line;
    front[1] = iterative != line ? iterative : nullptr;
    return true;
  }

  // Defender's last-reply cut (doc/mate_usage.md「守り側の最終応手カット」):
  // the defender is to move outside the final round with no pending decision
  // and the attacker has one move left after the reply. The cut applies no
  // reply, so it is not used when a reply may draw by repetition; it assumes
  // any attacker move next, so not when the prefix fixes that move.
  bool last_reply_cut_applies(const Game &game, int depth) const {
    return depth == 1 && game.current_player() != attacker_ &&
           !game.board.final_round && !game.board.waiting_noble &&
           !game.board.waiting_return &&
           !game.board.repetition_draw_within_reach() &&
           !prefix_fixes_turn(depth);
  }

  bool attacker_wins_after_any_reply(const Game &game,
                                     bool exact_refinement) const {
    CardList oracle_now;
    HiddenCards hidden;
    collect_hidden_cards(game, exact_refinement, oracle_now, hidden);
    return csplendor::solver_internal::attacker_wins_after_any_reply(
        game.board, attacker_, oracle_now, hidden);
  }

  // Hidden cards that may surface: in the exact search the deck arrays; in
  // the blank search the hidden unclaimed cards of every level that still has
  // a deck or a blank slot (`oracle_now`: those of blank-slot levels, which
  // the defender may buy now through the oracle moves).
  void collect_hidden_cards(const Game &game, bool exact_refinement,
                            CardList &oracle_now, HiddenCards &hidden) const {
    const Board &board = game.board;
    for (int level = 0; level < 3; ++level) {
      CardList &later = hidden.by_level[level];
      if (exact_refinement) {
        for (uint8_t card_id : board.decks[level])
          later.add(card_id);
        continue;
      }
      const bool blank = has_blank_slot_at_level(board, level);
      if (!blank && board.decks[level].empty())
        continue;
      for (uint8_t card_id : hidden_catalog_.hidden_at(level)) {
        if (reveal_state_.is_claimed(board, card_id))
          continue;
        later.add(card_id);
        if (blank)
          oracle_now.add(card_id);
      }
    }
  }

  // The attacker's remaining depth drops when the attacker's turn ends
  // (including VISIT_NOBLE); a purchase that waits for a noble or a return
  // is still the same turn. Every depth label follows this one rule.
  int child_depth(int depth, int mover, const Game &after) const {
    return depth -
           static_cast<int>(mover == attacker_ && after.current_player() != mover);
  }

  template <typename MemoType>
  void store_entry(MemoType &memo, const typename MemoType::key_type &key,
                   typename MemoType::mapped_type entry) {
    // Memory governor: when the table reaches the cap it is flushed and
    // refilled (the search stays exact; recent states are re-searched once).
    // Flushing keeps the hit rate high between flushes, unlike refusing new
    // entries, which starves the search of memoisation. 64-byte slots at a
    // load factor of at most 0.7: about 92 bytes per entry at the cap.
    CSPLENDOR_PERF_INC(SolverTtStores);
    if constexpr (MemoType::concurrent) {
      // The shared table keeps the first entry of a key and never flushes.
      memo.insert(key, entry);
    } else {
      using MemoEntry = typename MemoType::mapped_type;
      if constexpr (MemoEntry::tracks_persistence) {
        entry.set_generation(search_generation_);
        entry.set_last_touched(++cache_touch_counter_);
      }
      if (MemoEntry *existing = memo.find(key)) {
        *existing = entry;
        return;
      }
      if (memo.size() >= memo_cap_) {
        ++stats_.memo_flushes;
        memo.clear();
      }
      memo.insert(key, entry);
    }
  }

  void prefer_iterative_action(const StateKey &state, int depth,
                               int current_player,
                               std::vector<OrderedAction> &actions) {
    if (actions.size() < 2 || depth <= 0)
      return;
    for (int cached_depth = depth - 1; cached_depth >= 0; --cached_depth) {
      CSPLENDOR_PERF_TT_PROBE_SCOPE(iterative_memo_probe);
      const PersistentEntry *cached =
          find_exact(ExactDepthStateKey{state, cached_depth});
      CSPLENDOR_PERF_TT_PROBE_FINISH(iterative_memo_probe);
      if (cached != nullptr)
        CSPLENDOR_PERF_INC(SolverTtHits);
      if (cached == nullptr || !cached->has_action())
        continue;
      const bool useful = current_player == attacker_
                              ? cached->status() == ForceStatus::PROVEN
                              : cached->status() == ForceStatus::REFUTED;
      if (!useful)
        continue;
      const auto action = std::find_if(
          actions.begin(), actions.end(), [&](const OrderedAction &candidate) {
            return candidate.code == cached->action_code();
          });
      if (action == actions.end())
        continue;
      std::rotate(actions.begin(), action, action + 1);
      ++stats_.iterative_order_hits;
      return;
    }
  }

  template <typename Visitor>
  bool for_each_search_outcome(Game &game, const OrderedAction &ordered,
                               Visitor visitor) {
    if (ordered.oracle_card >= 0 || ordered.oracle_reserve) {
      ScopedBranchRollback rollback(*this, game);
      rollback.mark_mutated();
      if (!apply_tracked(game,
                         [&] { return apply_oracle_action(game, ordered); }))
        return false;
      return visitor(-1);
    }

    const Action action = Action::unpack(ordered.code);
    if (action.type == RESERVE_DECK)
      return for_each_deck_reserve_outcome(game, action, visitor);

    ScopedBranchRollback rollback(*this, game);
    rollback.mark_mutated();
    if (!apply_action_tracked(game, action))
      return false;
    return visitor(-1);
  }

  static bool no_blank_cut(Game &, const Action &) { return false; }

  // Every concrete outcome of `ordered`. `blank_cut(game, action)` is asked,
  // after the first reveal of a refill survived, whether one blank search
  // proves the remaining reveals (the proof DAG, frontier and root split
  // enumerate them all and pass no_blank_cut).
  template <typename Visitor, typename BlankCut = decltype(&no_blank_cut)>
  bool for_each_proof_outcome(Game &game, const OrderedAction &ordered,
                              Visitor visitor,
                              BlankCut blank_cut = &no_blank_cut) {
    const Action action = Action::unpack(ordered.code);
    if (action.type == RESERVE_DECK)
      return for_each_deck_reserve_outcome(game, action, visitor);

    const int level = visible_refill_level(action);
    if (level >= 0 && !game.board.decks[level].empty())
      return for_each_visible_refill_outcome(game, action, visitor, blank_cut);

    ScopedBranchRollback rollback(*this, game);
    rollback.mark_mutated();
    if (!apply_action_tracked(game, action))
      return false;
    return visitor(-1);
  }

  static bool is_replayable(const OrderedAction &ordered) {
    return ordered.oracle_card < 0 && !ordered.oracle_reserve;
  }

  template <typename Visitor, typename BlankCut>
  bool for_each_visible_refill_outcome(Game &game, const Action &action,
                                       Visitor visitor, BlankCut blank_cut) {
    const int level = visible_refill_level(action);
    const int slot = visible_refill_slot(game.board, action);
    if (level < 0 || level >= 3 || slot < 0 || game.board.decks[level].empty())
      return false;
#ifdef CSPLENDOR_REUSE_SEARCH_SCRATCH
    SearchScratch::Lease scratch_lease(scratch_);
    auto &cards = scratch_lease.get().reveal_cards;
#else
    std::vector<int> cards;
#endif
    visible_refill_cards(game, action, level, slot, cards);
    if (cards.empty())
      return false;
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
    RefillVisitCounter visits(action, cards.size());
#endif
    ScopedBranchRollback rollback(*this, game);
    size_t visited = 0;
    bool cut_tried = false;
    for (int card_id : cards) {
      if (visited == 1 && !cut_tried) {
        cut_tried = true;
        rollback.restore();
        rollback.mark_mutated();
        if (blank_cut(game, action))
          return true;
      }
      rollback.restore();
      rollback.mark_mutated();
      if (!apply_visible_refill_outcome(game, action, level, slot, card_id))
        continue;
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
      visits.visit();
#endif
      if (!visitor(card_id))
        return false;
      ++visited;
    }
    return true;
  }

  template <typename Visitor>
  bool for_each_deck_reserve_outcome(Game &game, const Action &action,
                                     Visitor visitor) {
#ifdef CSPLENDOR_REUSE_SEARCH_SCRATCH
    SearchScratch::Lease scratch_lease(scratch_);
    auto &cards = scratch_lease.get().reveal_cards;
#else
    std::vector<int> cards;
#endif
    deck_reserve_cards(game, action, cards);
    stats_.deck_reserve_candidates += cards.size();
    if (cards.empty())
      return false;
    ScopedBranchRollback rollback(*this, game);
    for (int card_id : cards) {
      rollback.restore();
      rollback.mark_mutated();
      if (!apply_deck_reserve_outcome(game, action, card_id))
        continue;
      ++stats_.deck_reserve_branches;
      if (!visitor(card_id))
        return false;
    }
    return true;
  }

  struct CardEquivalenceKey {
    int level = 0;
    int points = 0;
    int bonus = 0;
    std::array<uint8_t, 5> cost = {0};

    bool operator<(const CardEquivalenceKey &other) const {
      if (level != other.level)
        return level < other.level;
      if (points != other.points)
        return points < other.points;
      if (bonus != other.bonus)
        return bonus < other.bonus;
      return cost < other.cost;
    }
  };

  static CardEquivalenceKey card_equivalence_key(int card_id) {
    const Card &card = get_card(card_id);
    return CardEquivalenceKey{card.level, card.points, card.bonus, card.cost};
  }

  static bool
  remember_card_equivalence(std::set<CardEquivalenceKey> &legacy_seen,
                            CardEquivalenceMask &class_seen, int card_id) {
    CSPLENDOR_PERF_INC(SolverCardEquivalenceLookups);
    if (csplendor::solver_internal::card_equivalence_classes_enabled) {
      return class_seen.insert(
          csplendor::solver_internal::card_equivalence_class(card_id));
    }
    return legacy_seen.insert(card_equivalence_key(card_id)).second;
  }

  void deck_reserve_cards(const Game &game, const Action &action,
                          std::vector<int> &cards) const {
    const int level = action.deck_level;
    cards.clear();
    if (level < 0 || level >= 3 || game.board.decks[level].empty())
      return;
    std::set<CardEquivalenceKey> legacy_seen;
    CardEquivalenceMask class_seen;
    if (!csplendor::solver_internal::card_equivalence_classes_enabled)
      CSPLENDOR_PERF_INC(SolverTemporarySetAllocations);
    for (uint8_t card_id : game.board.decks[level]) {
      if (!reveal_state_.is_claimed(game.board, card_id) &&
          remember_card_equivalence(legacy_seen, class_seen, card_id))
        cards.push_back(static_cast<int>(card_id));
    }
    // Blank search: a card consumed into a blank slot left the deck array but
    // may sit in the real deck (doc/mate_usage.md, blank 意味論). In the exact
    // search every hidden unclaimed card is still in the array: nothing added.
    for (uint8_t card_id : consumed_hidden_cards(game.board, level)) {
      if (!reveal_state_.is_claimed(game.board, card_id) &&
          remember_card_equivalence(legacy_seen, class_seen, card_id))
        cards.push_back(static_cast<int>(card_id));
    }
    if (game.current_player() != attacker_ && cards.size() > 1) {
      CSPLENDOR_PERF_ADD(SolverDefenderReserveSortCandidates, cards.size());
      csplendor::solver_internal::sort_reveal_cards_by_score(
          cards, [&](int card_id) {
            return defender_reserved_card_threat_score(game, action, card_id);
          });
    }
    CSPLENDOR_PERF_ADD(SolverRevealCandidates, cards.size());
    record_reveal_scratch_size(cards.size());
  }

  // Cards of `level` hidden at the root that are no longer in the deck array
  // (consumed into blank slots); claimed ones are filtered by the caller.
  CardSet consumed_hidden_cards(const Board &board, int level) const {
    CardSet in_deck;
    if (reveal_state_.active()) {
      in_deck = reveal_state_.remaining_by_level()[level];
    } else {
      for (uint8_t card_id : board.decks[level])
        in_deck.add(card_id);
    }
    return hidden_catalog_.hidden_at(level).minus(in_deck);
  }

  static void record_reveal_scratch_size(size_t count) {
    if (count == 0)
      CSPLENDOR_PERF_INC(SolverScratchReveals0);
    else if (count <= 16)
      CSPLENDOR_PERF_INC(SolverScratchReveals1To16);
    else
      CSPLENDOR_PERF_INC(SolverScratchReveals17Plus);
  }

  static int defender_reserved_card_threat_score(const Game &game,
                                                 const Action &action,
                                                 int card_id) {
    CSPLENDOR_PERF_INC(SolverDefenderReserveScoreCalls);
    if (!is_valid_card_id(card_id))
      return 0;
    const Board &board = game.board;
    const PlayerState &player = board.players[board.current_player];
    std::array<int, 6> gems = {0};
    for (int color = 0; color < 6; ++color)
      gems[color] = static_cast<int>(player.gems[color]);
    if (board.bank[GOLD] > 0)
      ++gems[GOLD];
    for (int color = 0; color < 6; ++color)
      gems[color] -= static_cast<int>(action.return_gems[color]);

    const Card &card = get_card(card_id);
    int shortage = 0;
    for (int color = 0; color < 5; ++color) {
      const int need = std::max(0, static_cast<int>(card.cost[color]) -
                                       static_cast<int>(player.bonuses[color]));
      shortage += std::max(0, need - gems[color]);
    }
    const int gap = std::max(0, shortage - gems[GOLD]);
    std::array<uint8_t, 5> bonuses = player.bonuses;
    ++bonuses[card.bonus];
    const int noble_points = max_noble_points(board, bonuses);
    const int immediate_win_bonus = static_cast<int>(player.points) +
                                                static_cast<int>(card.points) +
                                                noble_points >=
                                            15
                                        ? 1000000
                                        : 0;
    return immediate_win_bonus + (gap == 0 ? 100000 : 0) +
           static_cast<int>(card.points) * 10000 + noble_points * 1000 -
           gap * 100 + static_cast<int>(card.bonus);
  }

  void visible_refill_cards(const Game &game, const Action &action,
                             int level, int slot, std::vector<int> &cards) const {
    cards.clear();
    if (level < 0 || level >= 3 || game.board.decks[level].empty())
      return;
    std::set<CardEquivalenceKey> legacy_seen;
    CardEquivalenceMask class_seen;
    if (!csplendor::solver_internal::card_equivalence_classes_enabled)
      CSPLENDOR_PERF_INC(SolverTemporarySetAllocations);
    for (uint8_t card_id : game.board.decks[level]) {
      if (!reveal_state_.is_claimed(game.board, card_id) &&
          remember_card_equivalence(legacy_seen, class_seen, card_id))
        cards.push_back(static_cast<int>(card_id));
    }
    CSPLENDOR_PERF_ADD(SolverRevealCandidates, cards.size());
    order_visible_refill_cards_by_blank_probe(game, action, level, slot, cards);
    record_reveal_scratch_size(cards.size());
  }

  void order_visible_refill_cards_by_blank_probe(
      const Game &game, const Action &action, int level, int slot,
      std::vector<int> &cards) const {
    if (cards.size() <= 1)
      return;
    Game blank = game.clone_light();
    if (!apply_visible_refill_blank_outcome(blank, action, level, slot))
      return;
    CSPLENDOR_PERF_ADD(SolverVisibleRefillSortCandidates, cards.size());
    csplendor::solver_internal::sort_reveal_cards_by_score(
        cards, [&](int card_id) {
          return reveal_counterexample_score(blank, level, card_id);
        });
  }

  static bool apply_visible_refill_blank_outcome(Game &game,
                                                 const Action &action,
                                                 int level, int slot) {
    if (level < 0 || level >= 3 || slot < 0 || slot >= Board::CARDS_PER_LEVEL ||
        game.board.decks[level].empty())
      return false;
    const bool previous_blank_refill = game.blank_refill_mode;
    game.blank_refill_mode = true;
    const bool applied = game.apply_trusted(action, false);
    game.blank_refill_mode = previous_blank_refill;
    return applied && game.board.visible[level][slot] == -1;
  }

  static int reveal_counterexample_score(const Game &blank, int level,
                                         int card_id) {
    CSPLENDOR_PERF_INC(SolverVisibleRefillScoreCalls);
    if (!is_valid_card_id(card_id))
      return 0;
    const Board &board = blank.board;
    if (board.is_game_over() || board.waiting_noble ||
        board.current_player >= Board::NUM_PLAYERS)
      return 0;
    const PlayerState &player = board.players[board.current_player];
    const Card &card = get_card(card_id);
    int score = static_cast<int>(card.points) * 10000 +
                static_cast<int>(card.bonus) * 100;
    if (player.can_afford(card)) {
      std::array<uint8_t, 5> bonuses = player.bonuses;
      ++bonuses[card.bonus];
      const int noble_points = max_noble_points(board, bonuses);
      score += 100000 + noble_points * 1000;
      if (static_cast<int>(player.points) + static_cast<int>(card.points) +
              noble_points >=
          15)
        score += 1000000;
    }
    if (player.can_reserve())
      score += level * 1000 + static_cast<int>(card.points) * 500;
    return score;
  }

  static int visible_refill_slot(const Board &board, const Action &action) {
    if (action.type != RESERVE_VISIBLE &&
        !(action.type == PURCHASE && !action.from_reserved))
      return -1;
    for (int level = 0; level < 3; ++level) {
      for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot) {
        if (board.visible[level][slot] == action.card_id)
          return slot;
      }
    }
    return -1;
  }

  static bool remove_card_from_deck_legacy(Board &board, int level,
                                           int card_id) {
    if (level < 0 || level >= 3)
      return false;
    auto &deck = board.decks[level];
    const auto it =
        std::find(deck.begin(), deck.end(), static_cast<uint8_t>(card_id));
    if (it == deck.end())
      return false;
    // Exact-reveal traversal can erase an arbitrary stack position. Every
    // following positional salt changes, so this path deliberately falls
    // back to the uncached oracle instead of using the normal top-pop delta.
    board.invalidate_hash();
    deck.erase(it);
    return true;
  }

  // Puts the reveal `card_id` on top of the deck. A card that is not in the
  // array was consumed into a blank slot (blank search only); it takes the
  // place of the current top card, which becomes consumed instead.
  bool prepare_reveal_card(Game &game, int level, int card_id) {
    auto &deck = game.board.decks[level];
    const bool in_deck =
        std::find(deck.begin(), deck.end(), static_cast<uint8_t>(card_id)) !=
        deck.end();
    if (reveal_state_.active()) {
      if (in_deck ? reveal_state_.move_deck_card_to_back(game.board, level,
                                                         card_id)
                  : reveal_state_.replace_deck_top(game.board, level, card_id))
        return true;
      if (reveal_state_.active())
        return false;
    }
    if (in_deck) {
      if (!remove_card_from_deck_legacy(game.board, level, card_id))
        return false;
      return deck.try_push_back(static_cast<uint8_t>(card_id));
    }
    if (deck.empty())
      return false;
    game.board.invalidate_hash();
    deck.back() = static_cast<uint8_t>(card_id);
    return true;
  }

  bool apply_visible_refill_outcome(Game &game, const Action &action, int level,
                                  int slot, int card_id) {
#ifdef CSPLENDOR_PERF_INSTRUMENTATION
    if (action.type == PURCHASE)
      CSPLENDOR_PERF_INC(SolverVisiblePurchaseApplyCalls);
#endif
    if (!is_valid_card_id(card_id) || get_card(card_id).level - 1 != level ||
        slot < 0 || slot >= Board::CARDS_PER_LEVEL ||
        !prepare_reveal_card(game, level, card_id))
      return false;
    const bool previous_blank_refill = game.blank_refill_mode;
    game.blank_refill_mode = false;
    const bool applied = apply_action_tracked(game, action);
    game.blank_refill_mode = previous_blank_refill;
    if (!applied)
      return false;
    if (game.board.visible[level][slot] != card_id)
      return false;
    return true;
  }

  bool apply_deck_reserve_outcome(Game &game, const Action &action,
                                  int card_id) {
    Board &board = game.board;
    if (board.is_game_over() || board.waiting_noble || board.waiting_return ||
        board.current_player >= Board::NUM_PLAYERS ||
        action.type != RESERVE_DECK || action.deck_level < 0 ||
        action.deck_level >= 3 || board.decks[action.deck_level].empty())
      return false;
    const int reserving_player = board.current_player;
    PlayerState &player = board.players[reserving_player];
    if (!player.can_reserve() || !is_valid_card_id(card_id) ||
        get_card(card_id).level - 1 != action.deck_level)
      return false;

    if (!prepare_reveal_card(game, action.deck_level, card_id))
      return false;
    if (!apply_action_tracked(game, action))
      return false;
    const PlayerState &reserved_by = board.players[reserving_player];
    return std::find(reserved_by.reserved.begin(), reserved_by.reserved.end(),
                     card_id) != reserved_by.reserved.end();
  }

  static int visible_refill_level(const Action &action) {
    if (action.type == RESERVE_VISIBLE)
      return get_card(action.card_id).level - 1;
    if (action.type == PURCHASE && !action.from_reserved)
      return get_card(action.card_id).level - 1;
    return -1;
  }

  static bool can_resolve_final_round(const Game &game) {
    return game.board.final_round && !game.board.waiting_noble &&
           !game.board.waiting_return && game.current_player() == 1;
  }

  // A final-round node the direct rule did not decide: every move expanded.
  template <typename EntryType>
  EntryType resolve_final_round(Game &game, bool exact_refinement) {
    if (max_final_round_score(game) < game.board.players[0].points) {
      ++stats_.final_round_score_prunes;
      return EntryType{attacker_ == 0 ? ForceStatus::PROVEN
                                      : ForceStatus::REFUTED,
                       0, -1, false, 0};
    }

    const int current_player = game.current_player();
    const std::vector<OrderedAction> actions =
        exact_refinement ? proof_ordered_actions(game) : ordered_actions(game);
    stats_.legal_moves += actions.size();
    if (actions.empty())
      return EntryType{ForceStatus::REFUTED, 0, -1, false, 0};

    bool has_unknown = false;
    EntryType representative;
    representative.set_action_count(actions.size());
    for (const OrderedAction &ordered : actions) {
      ScopedBranchRollback rollback(*this, game);
      rollback.mark_mutated();
      const Action action = Action::unpack(ordered.code);
      const int reveal_card = final_round_representative_reveal(game, action);
      if (!apply_action_tracked(game, action))
        continue;
      const ForceStatus child = has_pending_decision(game)
                                    ? resolve_final_round_pending(game)
                                    : terminal_status(game);

      if (!representative.has_action()) {
        representative =
            EntryType{child, ordered.code,   reveal_card,
                      true,  actions.size(), is_replayable(ordered)};
      }
      if (current_player == attacker_ && child == ForceStatus::PROVEN)
        return EntryType{ForceStatus::PROVEN, ordered.code,
                         reveal_card,         true,
                         actions.size(),      is_replayable(ordered)};
      if (current_player != attacker_ && child == ForceStatus::REFUTED)
        return EntryType{ForceStatus::REFUTED, ordered.code,
                         reveal_card,          true,
                         actions.size(),       is_replayable(ordered)};
      has_unknown = has_unknown || child == ForceStatus::UNKNOWN;
    }

    representative.set_status(has_unknown ? ForceStatus::UNKNOWN
                              : current_player == attacker_
                                  ? ForceStatus::REFUTED
                                  : ForceStatus::PROVEN);
    return representative;
  }

  static bool has_pending_decision(const Game &game) {
    return game.board.waiting_noble || game.board.waiting_return;
  }

  // Resolves the remaining same-turn decisions of the last final-round turn
  // (a token return, then possibly a noble choice) before the game ends.
  ForceStatus resolve_final_round_pending(Game &game) {
    const int current_player = game.current_player();
    const std::vector<OrderedAction> actions = proof_ordered_actions(game);
    stats_.legal_moves += actions.size();
    bool has_unknown = false;
    for (const OrderedAction &ordered : actions) {
      ScopedBranchRollback rollback(*this, game);
      rollback.mark_mutated();
      if (!apply_action_code_tracked(game, ordered.code))
        continue;
      const ForceStatus child = has_pending_decision(game)
                                    ? resolve_final_round_pending(game)
                                    : terminal_status(game);
      if (current_player == attacker_ && child == ForceStatus::PROVEN)
        return ForceStatus::PROVEN;
      if (current_player != attacker_ && child == ForceStatus::REFUTED)
        return ForceStatus::REFUTED;
      has_unknown = has_unknown || child == ForceStatus::UNKNOWN;
    }
    return has_unknown                   ? ForceStatus::UNKNOWN
           : current_player == attacker_ ? ForceStatus::REFUTED
                                         : ForceStatus::PROVEN;
  }

  static int final_round_representative_reveal(const Game &game,
                                               const Action &action) {
    if (action.type == RESERVE_DECK) {
      const int level = action.deck_level;
      if (level >= 0 && level < 3 && !game.board.decks[level].empty())
        return static_cast<int>(game.board.decks[level].back());
    }
    const int level = visible_refill_level(action);
    if (level >= 0 && !game.board.decks[level].empty())
      return static_cast<int>(game.board.decks[level].back());
    return -1;
  }

  ForceStatus terminal_status(const Game &game) {
    if (!game.is_game_over())
      return ForceStatus::UNKNOWN;
    ++stats_.terminal_nodes;
    return game.winner() == attacker_ ? ForceStatus::PROVEN
                                      : ForceStatus::REFUTED;
  }

  static int max_final_round_score(const Game &game) {
    const Board &board = game.board;
    const PlayerState &player = board.players[1];
    int max_score = static_cast<int>(player.points) +
                    max_noble_points(board, player.bonuses);
    for (int level = 0; level < 3; ++level) {
      for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot)
        max_score = std::max(
            max_score,
            score_after_purchase(board, player, board.visible[level][slot]));
    }
    for (int slot = 0; slot < Board::MAX_RESERVED; ++slot)
      max_score =
          std::max(max_score,
                   score_after_purchase(board, player, player.reserved[slot]));
    return max_score;
  }

  bool resolve_final_round_direct(const Game &game, ForceStatus &status,
                                  bool exact_refinement) const {
    const Board &board = game.board;
    const PlayerState &player = board.players[1];
    const bool allow_oracle = !exact_refinement && attacker_ != 1;
    bool has_action = false;
    bool has_player0_only_outcomes = true;
    bool has_player1_win = false;
    const auto consider = [&](int points, int purchased_count) {
      has_action = true;
      const int winner = final_round_winner(board, points, purchased_count);
      has_player0_only_outcomes = has_player0_only_outcomes && winner == 0;
      has_player1_win = has_player1_win || winner == 1;
    };

    if (has_nonpurchase_action(board, allow_oracle)) {
      consider(static_cast<int>(player.points) +
                   max_noble_points(board, player.bonuses),
               player.purchased_count);
    }
    for (int level = 0; level < 3; ++level) {
      for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot)
        consider_purchase(board, player, board.visible[level][slot], consider);
    }
    for (int slot = 0; slot < Board::MAX_RESERVED; ++slot)
      consider_purchase(board, player, player.reserved[slot], consider);
    if (allow_oracle) {
      for (int card_id = 0; card_id < CARD_COUNT; ++card_id) {
        if (hidden_catalog_.is_initially_hidden(card_id) &&
            !reveal_state_.is_claimed(board, card_id) &&
            has_blank_slot_at_level(board, get_card(card_id).level - 1))
          consider_purchase(board, player, card_id, consider);
      }
    }

    if (!has_action)
      return false;
    status = attacker_ == 0 ? (has_player0_only_outcomes ? ForceStatus::PROVEN
                                                         : ForceStatus::REFUTED)
                            : (has_player1_win ? ForceStatus::PROVEN
                                               : ForceStatus::REFUTED);
    return true;
  }

  template <typename Visitor>
  static void consider_purchase(const Board &board, const PlayerState &player,
                                int card_id, Visitor visitor) {
    if (!is_valid_card_id(card_id))
      return;
    const Card &card = get_card(card_id);
    if (!player.can_afford(card))
      return;
    std::array<uint8_t, 5> bonuses = player.bonuses;
    ++bonuses[card.bonus];
    visitor(static_cast<int>(player.points) + card.points +
                max_noble_points(board, bonuses),
            player.purchased_count + 1);
  }

  static bool has_nonpurchase_action(const Board &board, bool allow_oracle) {
    if (allow_oracle && has_blank_slot(board))
      return true;
    for (int color = 0; color < 5; ++color) {
      if (board.bank[color] > 0)
        return true;
    }
    if (!board.players[1].can_reserve())
      return false;
    for (int level = 0; level < 3; ++level) {
      for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot) {
        if (is_valid_card_id(board.visible[level][slot]))
          return true;
      }
    }
    return false;
  }

  static bool has_blank_slot(const Board &board) {
    for (int level = 0; level < 3; ++level) {
      if (has_blank_slot_at_level(board, level))
        return true;
    }
    return false;
  }

  static bool has_blank_slot_at_level(const Board &board, int level) {
    for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot) {
      if (!is_valid_card_id(board.visible[level][slot]))
        return true;
    }
    return false;
  }

  static int final_round_winner(const Board &board, int player1_points,
                                int player1_purchased_count) {
    const PlayerState &player0 = board.players[0];
    if (player0.points > player1_points)
      return 0;
    if (player1_points > player0.points)
      return 1;
    if (player0.purchased_count < player1_purchased_count)
      return 0;
    if (player1_purchased_count < player0.purchased_count)
      return 1;
    return -2;
  }

  std::vector<OrderedAction> ordered_actions(const Game &game) {
    std::vector<OrderedAction> actions;
    fill_ordered_actions(game, actions, false);
    return actions;
  }

  void fill_ordered_actions(const Game &game,
                             std::vector<OrderedAction> &actions, bool exact) {
    ordinary_ordered_actions(game, actions);
    if (!exact && game.current_player() != attacker_ && !game.board.waiting_noble &&
        !game.board.waiting_return)
      add_oracle_actions(game, actions);
    if (!exact)
      std::sort(actions.begin(), actions.end());
  }

  static std::vector<OrderedAction> proof_ordered_actions(const Game &game) {
    return ordinary_ordered_actions(game);
  }

  // The attacker's last move outside the final round: only the moves that
  // end the turn at 15 points, generated directly (doc/mate_usage.md
  // 「最終手の直接生成」); the same set and order as filtering every move.
  static void fill_winning_last_moves(const Game &game,
                                      std::vector<OrderedAction> &actions) {
    actions.clear();
    csplendor::solver_internal::for_each_winning_last_move(
        game, [&](uint64_t code) {
          actions.push_back(ordered_action(Action::unpack(code), code));
        });
    std::sort(actions.begin(), actions.end());
  }

  static std::vector<OrderedAction> ordinary_ordered_actions(const Game &game) {
    std::vector<OrderedAction> actions;
    ordinary_ordered_actions(game, actions);
    return actions;
  }

  static void ordinary_ordered_actions(const Game &game,
                                       std::vector<OrderedAction> &actions) {
    actions.clear();
    for (uint64_t code : game.legal_action_codes()) {
      const Action action = Action::unpack(code);
      actions.push_back(ordered_action(action, code));
    }
    std::sort(actions.begin(), actions.end());
    if (actions.empty())
      CSPLENDOR_PERF_INC(SolverScratchActions0);
    else if (actions.size() <= 16)
      CSPLENDOR_PERF_INC(SolverScratchActions1To16);
    else
      CSPLENDOR_PERF_INC(SolverScratchActions17Plus);
  }

  void add_oracle_actions(const Game &game,
                          std::vector<OrderedAction> &actions) {
    add_oracle_purchases(game, actions);
    add_oracle_reserves(game, actions);
  }

  void add_oracle_purchases(const Game &game,
                            std::vector<OrderedAction> &actions) {
    const PlayerState &player = game.board.players[game.current_player()];
    for (int card_id = 0; card_id < CARD_COUNT; ++card_id) {
      if (!hidden_catalog_.is_initially_hidden(card_id) ||
          reveal_state_.is_claimed(game.board, card_id) ||
          !has_blank_slot_at_level(game.board, get_card(card_id).level - 1))
        continue;
      const Card &card = get_card(card_id);
      if (!player.can_afford(card))
        continue;
      std::array<int, 5> effective_cost = {0};
      for (int color = 0; color < 5; ++color) {
        effective_cost[color] =
            std::max(0, static_cast<int>(card.cost[color]) -
                            static_cast<int>(player.bonuses[color]));
      }
      add_oracle_purchase_actions(player, card, effective_cost, 0, 0, {},
                                  actions);
    }
  }

  void add_oracle_reserves(const Game &game,
                           std::vector<OrderedAction> &actions) {
    const PlayerState &player = game.board.players[game.current_player()];
    if (player.can_reserve()) {
      for (int card_id = 0; card_id < CARD_COUNT; ++card_id) {
        const int level = get_card(card_id).level - 1;
        // While the deck has cards, RESERVE_DECK enumerates every hidden
        // unclaimed card of the level and reaches the same blank state as
        // this oracle reservation (doc/mate_usage.md, oracle 予約の重複除去).
        if (!hidden_catalog_.is_initially_hidden(card_id) ||
            reveal_state_.is_claimed(game.board, card_id) ||
            !has_blank_slot_at_level(game.board, level) ||
            !game.board.decks[level].empty())
          continue;
        // A return, if needed, is a separate RETURN_GEM decision chosen
        // after the reserved card is known (Board::waiting_return).
        add_oracle_reserve_action(card_id, -1, actions);
      }
    }
  }

  void add_oracle_reserve_action(int card_id, int return_color,
                                 std::vector<OrderedAction> &actions) {
    OrderedAction action;
    action.rank = 1;
    action.oracle_reserve = true;
    action.oracle_reserve_card = card_id;
    action.oracle_return_color = return_color;
    actions.push_back(action);
    ++stats_.oracle_reserve_actions;
  }

  void add_oracle_purchase_actions(const PlayerState &player, const Card &card,
                                   const std::array<int, 5> &effective_cost,
                                   int color, int gold_used,
                                   std::array<uint8_t, 5> gold_as,
                                   std::vector<OrderedAction> &actions) {
    if (color == 5) {
      OrderedAction action;
      action.rank = 0;
      action.neg_points = -static_cast<int>(card.points);
      action.oracle_card = card.id;
      action.oracle_gold_as = gold_as;
      actions.push_back(action);
      ++stats_.oracle_purchase_actions;
      return;
    }
    const int min_gold = std::max(0, effective_cost[color] -
                                         static_cast<int>(player.gems[color]));
    const int max_gold = std::min(
        effective_cost[color], static_cast<int>(player.gems[GOLD]) - gold_used);
    for (int amount = min_gold; amount <= max_gold; ++amount) {
      gold_as[color] = static_cast<uint8_t>(amount);
      add_oracle_purchase_actions(player, card, effective_cost, color + 1,
                                  gold_used + amount, gold_as, actions);
    }
  }

  template <bool MaintainExactHash>
  bool apply_oracle_action_with_mutator(Game &game,
                                        const OrderedAction &ordered) const {
    Board &board = game.board;
    if (board.is_game_over() || board.waiting_noble || board.waiting_return ||
        board.current_player >= Board::NUM_PLAYERS)
      return false;
    PlayerState &player = board.players[board.current_player];
    if (ordered.oracle_card >= 0 && !is_valid_card_id(ordered.oracle_card))
      return false;
    Board::RuleMutator<MaintainExactHash> mutation(board);
    if (ordered.oracle_card >= 0) {
      const Card &card = get_card(ordered.oracle_card);
      if (!player.can_afford(card))
        return false;
      if (!csplendor::detail::purchase_card<true>(board, mutation, card,
                                                  ordered.oracle_gold_as))
        return false;
    } else if (ordered.oracle_reserve) {
      if (!player.can_reserve() ||
          !is_valid_card_id(ordered.oracle_reserve_card) ||
          !hidden_catalog_.is_initially_hidden(ordered.oracle_reserve_card) ||
          reveal_state_.is_claimed(board, ordered.oracle_reserve_card) ||
          !has_blank_slot_at_level(
              board, get_card(ordered.oracle_reserve_card).level - 1))
        return false;
      csplendor::detail::reserve_card_unchecked(
          board, mutation, ordered.oracle_reserve_card, true);
      csplendor::detail::grant_reserve_gold(board, mutation);
    } else {
      return false;
    }
    // The real purchase or reservation of the blank slot's card refills the
    // slot from the deck: consume one deck card so the deck keeps its real
    // size (the slot stays blank; the consumed card stays hidden and unclaimed).
    const int level =
        get_card(ordered.oracle_card >= 0 ? ordered.oracle_card
                                          : ordered.oracle_reserve_card)
            .level -
        1;
    if (!board.decks[level].empty())
      mutation.pop_deck(level);
    // As for a deck reservation, any excess token is returned by a following
    // RETURN_GEM decision of the same player.
    if (ordered.oracle_reserve && player.total_gems() > Board::MAX_TOKENS) {
      mutation.set_waiting_return(true);
      csplendor::detail::record_decision_outcome(board, mutation, false, 0);
      mutation.commit();
      return true;
    }
    csplendor::detail::finish_standard_action(board, mutation);
    csplendor::detail::record_decision_outcome(board, mutation, false, 0);
    mutation.commit();
    return true;
  }

  bool apply_oracle_action(Game &game, const OrderedAction &ordered) const {
#ifdef CSPLENDOR_INCREMENTAL_EXACT_HASH
    if (game.board.hash_valid)
      return apply_oracle_action_with_mutator<true>(game, ordered);
#endif
    return apply_oracle_action_with_mutator<false>(game, ordered);
  }

  size_t strict_preferred_prefix() const {
    return strict_preferred_attacker_actions_
               ? preferred_attacker_actions_.size()
               : strict_preferred_attacker_prefix_;
  }

  // Whether the strict prefix fixes the attacker turn at `depth` (turns are
  // counted as the depth counts them).
  bool prefix_fixes_turn(int depth) const {
    const int index = depth_ - depth;
    return index >= 0 && static_cast<size_t>(index) < strict_preferred_prefix();
  }

  // The move the caller fixed at this node (doc/mate_usage.md「攻め側の手の
  // 固定」): the required root action at the root, else the strict prefix's
  // move for the first decision of each attacker turn; the pending decisions
  // of the same turn stay free. A prefix longer than the preferred list fixes
  // a code no action has.
  std::optional<uint64_t> fixed_attacker_action(const Game &game, int depth,
                                                bool is_root) const {
    if (game.current_player() != attacker_)
      return std::nullopt;
    if (is_root && required_root_action_ != UINT64_MAX)
      return required_root_action_;
    if (!prefix_fixes_turn(depth) || (!is_root && has_pending_decision(game)))
      return std::nullopt;
    const size_t index = static_cast<size_t>(depth_ - depth);
    return index < preferred_attacker_actions_.size()
               ? preferred_attacker_actions_[index]
               : UINT64_MAX;
  }

  bool attacker_moves_fixed(const Game &game, int depth, bool is_root) const {
    return fixed_attacker_action(game, depth, is_root).has_value();
  }

  std::vector<OrderedAction>
  forced_attacker_actions(const Game &game,
                          const std::vector<OrderedAction> &actions, int depth,
                          bool is_root = false) {
    if (const auto fixed = fixed_attacker_action(game, depth, is_root)) {
      std::vector<OrderedAction> required;
      std::copy_if(actions.begin(), actions.end(), std::back_inserter(required),
                   [&](const OrderedAction &action) {
                     return action.code == *fixed;
                   });
      return required;
    }

    if (exhaustive_attacker_actions_) {
      std::vector<OrderedAction> exhaustive = actions;
      prefer_candidate_action(exhaustive, depth);
      return exhaustive;
    }

    std::vector<OrderedAction> filtered;
    if (csplendor::solver_internal::compact_forced_actions_enabled) {
      const auto score = [&](const Action &action) {
        return attacker_take_score(game, action);
      };
      const int index = depth_ - depth;
      if (index >= 0 &&
          index < static_cast<int>(preferred_attacker_actions_.size())) {
        filtered = csplendor::solver_internal::compact_forced_attacker_actions<
            ATTACKER_TAKE_LIMIT, ATTACKER_RESERVE_LIMIT, true>(
            actions, score, preferred_attacker_actions_[index]);
      } else {
        filtered = csplendor::solver_internal::compact_forced_attacker_actions<
            ATTACKER_TAKE_LIMIT, ATTACKER_RESERVE_LIMIT>(actions, score);
      }
    } else {
      std::vector<OrderedAction> purchases;
      std::vector<std::pair<int, OrderedAction>> takes;
      std::vector<OrderedAction> reserves;
      std::vector<OrderedAction> passthrough;
      for (const OrderedAction &ordered : actions) {
        const Action action = Action::unpack(ordered.code);
        switch (action.type) {
        case PURCHASE:
        case VISIT_NOBLE:
          purchases.push_back(ordered);
          break;
        case TAKE_DIFFERENT:
        case TAKE_SAME:
          takes.push_back({attacker_take_score(game, action), ordered});
          break;
        case RESERVE_VISIBLE:
          reserves.push_back(ordered);
          break;
        default:
          passthrough.push_back(ordered);
          break;
        }
      }

      std::sort(takes.begin(), takes.end(),
                [](const auto &left, const auto &right) {
                  if (left.first != right.first)
                    return left.first > right.first;
                  return left.second < right.second;
                });
      std::sort(reserves.begin(), reserves.end());
      prefer_candidate_action_by(
          takes, depth, [](const auto &item) { return item.second.code; });
      prefer_candidate_action(reserves, depth);

      filtered.insert(filtered.end(), purchases.begin(), purchases.end());
      for (size_t index = 0;
           index < takes.size() && index < ATTACKER_TAKE_LIMIT; ++index)
        filtered.push_back(takes[index].second);
      for (size_t index = 0;
           index < reserves.size() && index < ATTACKER_RESERVE_LIMIT; ++index)
        filtered.push_back(reserves[index]);
      filtered.insert(filtered.end(), passthrough.begin(), passthrough.end());
    }
    prefer_candidate_action(filtered, depth);
    return filtered;
  }

  // Stable reorder of `actions` by the hint list of this position (hinted
  // actions first, in hint order; the rest keep their order). At attacker
  // nodes with a restriction, only the first k hinted legal actions remain.
  void apply_order_hints(uint64_t board_hash, bool attacker_node,
                         std::vector<OrderedAction> &actions) {
    if (!order_hints_ || actions.size() < 2)
      return;
    ++stats_.hint_lookups;
    const auto it = order_hints_->find(board_hash);
    if (it == order_hints_->end())
      return;
    const std::vector<uint64_t> &hinted = it->second;
    if (hinted.empty())
      return;
    ++stats_.hint_hits;
    const auto rank_of = [&](uint64_t code) {
      for (size_t index = 0; index < hinted.size(); ++index)
        if (hinted[index] == code)
          return index;
      return hinted.size();
    };
    std::vector<std::pair<size_t, size_t>> order; // (rank, original index)
    order.reserve(actions.size());
    for (size_t index = 0; index < actions.size(); ++index)
      order.emplace_back(rank_of(actions[index].code), index);
    std::stable_sort(order.begin(), order.end(),
                     [](const auto &left, const auto &right) {
                       return left.first < right.first;
                     });
    std::vector<OrderedAction> reordered;
    reordered.reserve(actions.size());
    size_t hinted_legal = 0;
    for (const auto &entry : order) {
      if (entry.first < hinted.size())
        ++hinted_legal;
      reordered.push_back(actions[entry.second]);
    }
    if (attacker_node && hint_restrict_top_k_ > 0 && hinted_legal > 0) {
      const size_t keep =
          std::min<size_t>(hinted_legal, static_cast<size_t>(hint_restrict_top_k_));
      if (keep < reordered.size()) {
        reordered.resize(keep);
        ++stats_.hint_restricted_nodes;
      }
    }
    actions.swap(reordered);
  }

  // Try the move remembered for this attacker line first (see line_proofs_).
  void prefer_line_move(bool attacker_node, std::vector<OrderedAction> &actions) {
    if (!line_transplant_ || actions.size() < 2)
      return;
    const auto &table = attacker_node ? line_proofs_ : line_refutations_;
    const auto *slot = table.find(line_hash_);
    if (slot == nullptr)
      return;
    const uint64_t code = slot->code;
    const auto found = std::find_if(actions.begin(), actions.end(),
                                    [&](const OrderedAction &a) { return a.code == code; });
    if (found == actions.end() || found == actions.begin())
      return;
    std::rotate(actions.begin(), found, found + 1);
    ++stats_.line_order_hits;
  }

  // Attacker: drop token takes. Defender: keep one payment pattern per card
  // (fewest gold; ties by the first generated), everything else untouched.
  void filter_probe_actions(bool attacker_node, std::vector<OrderedAction> &actions) {
    if (!no_take_probe_)
      return;
    std::vector<OrderedAction> kept;
    kept.reserve(actions.size());
    if (attacker_node) {
      for (const OrderedAction &ordered : actions) {
        const Action action = Action::unpack(ordered.code);
        if (action.type != TAKE_DIFFERENT && action.type != TAKE_SAME)
          kept.push_back(ordered);
      }
      stats_.probe_dropped_actions += actions.size() - kept.size();
      actions.swap(kept);
      return;
    }
    // (card, from_reserved) -> index into kept, gold used
    std::vector<std::pair<int, int>> best;  // code slot in kept, gold count
    std::vector<int> best_key;
    for (const OrderedAction &ordered : actions) {
      const Action action = Action::unpack(ordered.code);
      if (action.type != PURCHASE || ordered.oracle_card >= 0) {
        kept.push_back(ordered);
        continue;
      }
      int gold = 0;
      for (int color = 0; color < 5; ++color)
        gold += action.gold_as[color];
      const int key = static_cast<int>(action.card_id) * 2 + (action.from_reserved ? 1 : 0);
      size_t found = best_key.size();
      for (size_t i = 0; i < best_key.size(); ++i)
        if (best_key[i] == key) {
          found = i;
          break;
        }
      if (found == best_key.size()) {
        best_key.push_back(key);
        best.emplace_back(static_cast<int>(kept.size()), gold);
        kept.push_back(ordered);
      } else if (gold < best[found].second) {
        kept[static_cast<size_t>(best[found].first)] = ordered;
        best[found].second = gold;
      }
    }
    stats_.probe_dropped_actions += actions.size() - kept.size();
    actions.swap(kept);
  }

  static uint64_t mix_line_hash(uint64_t hash, uint64_t code) noexcept {
    uint64_t z = hash ^ (code + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2));
    z ^= z >> 30;
    z *= 0xBF58476D1CE4E5B9ull;
    z ^= z >> 27;
    z *= 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }


  // ---- Probabilistic mate ("near mate") -------------------------------
  // Same tree as the exact proof search: attacker nodes take the maximum,
  // defender nodes the minimum, a reveal takes the weighted mean over the
  // equivalence classes of the tier's deck. Leaves are exact outcomes only.
  // Star1-style windows: a returned value v is exact when alpha < v < beta,
  // an upper bound when v <= alpha and a lower bound when v >= beta.

  struct WeightedOutcome {
    int card = -1;
    int weight = 1;
  };
  // One entry per equivalence class of a deck, plus the no-reveal outcome.
  using WeightedOutcomes = FixedStack<WeightedOutcome, Board::MAX_DECK_SIZE + 1>;

  // Reveal classes of the deck drawn by `action` (purchase/visible reserve
  // refill or deck reservation), with class multiplicities. Empty when the
  // action draws nothing.
  void weighted_outcomes(const Game &game, const Action &action, int &level,
                         int &slot, WeightedOutcomes &outcomes) const {
    outcomes.clear();
    level = -1;
    slot = -1;
    if (action.type == RESERVE_DECK) {
      level = action.deck_level;
    } else {
      level = visible_refill_level(action);
      if (level >= 0)
        slot = visible_refill_slot(game.board, action);
    }
    if (level < 0 || level >= 3 || game.board.decks[level].empty() ||
        (action.type != RESERVE_DECK && slot < 0)) {
      level = -1;
      return;
    }
    // Equivalence classes coincide exactly with same_card_equivalence_tuple
    // (static_assert in solver_card_equivalence.h); the first card of each
    // class in deck order stays its representative.
    csplendor::solver_internal::CardEquivalenceMask seen;
    std::array<uint8_t, 128> position_of_class;
    for (uint8_t card_id : game.board.decks[level]) {
      if (reveal_state_.is_claimed(game.board, card_id))
        continue;
      const uint8_t class_id =
          csplendor::solver_internal::card_equivalence_class(card_id);
      if (seen.insert(class_id)) {
        position_of_class[class_id] = static_cast<uint8_t>(outcomes.size());
        outcomes.push_back_unchecked(
            WeightedOutcome{static_cast<int>(card_id), 1});
      } else {
        ++outcomes[position_of_class[class_id]].weight;
      }
    }
  }

  static double clamp01(double value) {
    return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
  }

  // Weighted mean over the outcomes of one action (fail-soft in the window).
  double action_probability(Game &game, const OrderedAction &ordered, DepthPath &path,
                            int depth, double alpha, double beta,
                            std::vector<NearMateReveal> *log) {
    const Action action = Action::unpack(ordered.code);
    const int current_player = game.current_player();
    int level = -1, slot = -1;
    WeightedOutcomes outcomes;
    weighted_outcomes(game, action, level, slot, outcomes);
    if (outcomes.empty())
      outcomes.push_back_unchecked(WeightedOutcome{-1, 1});
    double total = 0.0;
    for (const WeightedOutcome &outcome : outcomes)
      total += outcome.weight;
    double acc = 0.0;       // sum of weight * value over evaluated outcomes
    double remaining = total;
    ScopedBranchRollback rollback(*this, game);
    for (const WeightedOutcome &outcome : outcomes) {
      rollback.restore();
      rollback.mark_mutated();
      bool applied;
      if (outcome.card < 0)
        applied = apply_action_tracked(game, action);
      else if (action.type == RESERVE_DECK)
        applied = apply_deck_reserve_outcome(game, action, outcome.card);
      else
        applied = apply_visible_refill_outcome(game, action, level, slot, outcome.card);
      if (!applied)
        throw std::logic_error("near-mate outcome failed to apply");
      const int next_depth = child_depth(depth, current_player, game);
      const double w = outcome.weight;
      // Window for this child so that the mean can still cross alpha/beta.
      const double child_alpha = clamp01((alpha * total - acc - (remaining - w)) / w);
      const double child_beta = clamp01((beta * total - acc) / w);
      double value;
      if (child_alpha >= child_beta) {
        // The window is empty: any value decides the mean's side; search
        // with the tight window to learn which side.
        value = win_probability(game, path, next_depth, child_alpha, child_alpha + 1e-9);
      } else {
        value = win_probability(game, path, next_depth, child_alpha, child_beta);
      }
      if (log != nullptr)
        log->push_back(NearMateReveal{outcome.card, outcome.weight, value});
      acc += w * value;
      remaining -= w;
      const double upper = (acc + remaining) / total;
      const double lower = acc / total;
      if (upper <= alpha)
        return upper; // fail low: true mean <= upper
      if (lower >= beta)
        return lower; // fail high: true mean >= lower
    }
    return acc / total;
  }

  double win_probability(Game &game, DepthPath &path, int depth, double alpha,
                         double beta) {
    check_limits();
    ++stats_.nodes;
    if (game.is_game_over()) {
      ++stats_.terminal_nodes;
      return game.winner() == attacker_ ? 1.0 : 0.0;
    }
    if (game.current_player() == attacker_ && depth <= 0)
      return 0.0;
    const DepthStateKey key{state_key(game, true), depth};
    const auto memo_it = prob_memo_.find(key);
    if (memo_it != prob_memo_.end()) {
      ++stats_.memo_hits;
      const ProbBounds bounds = memo_it->second;
      if (bounds.lo >= bounds.hi)
        return bounds.lo;
      if (bounds.lo >= beta)
        return bounds.lo;
      if (bounds.hi <= alpha)
        return bounds.hi;
      alpha = std::max<double>(alpha, bounds.lo);
      beta = std::min<double>(beta, bounds.hi);
    }
    if (path.contains(key)) {
      ++stats_.terminal_nodes;
      return 0.0; // repetition inside the horizon: no forced win counted
    }
    const bool last_move = last_move_cut_applies(game, attacker_, depth);
    if (last_move && !can_win_this_turn(game.board)) {
      ++stats_.terminal_nodes;
      return 0.0;
    }
    const bool attacker_node = game.current_player() == attacker_;
    std::vector<OrderedAction> actions;
    if (last_move)
      fill_winning_last_moves(game, actions);
    else
      ordinary_ordered_actions(game, actions);
    filter_probe_actions(attacker_node, actions);
    apply_order_hints(key.state.board_hash(), attacker_node, actions);
    prefer_line_move(attacker_node, actions);
    stats_.legal_moves += actions.size();
    if (actions.empty()) {
      ++stats_.terminal_nodes;
      return 0.0;
    }
    ScopedPathEntry<DepthPath> path_entry(path, key);
    const double alpha0 = alpha, beta0 = beta;
    double best = attacker_node ? 0.0 : 1.0;
    uint64_t best_code = actions.front().code;
    for (const OrderedAction &ordered : actions) {
      const uint64_t line_before = line_hash_;
      if (attacker_node)
        line_hash_ = mix_line_hash(line_before, ordered.code);
      double value;
      try {
        value = attacker_node
                    ? action_probability(game, ordered, path, depth, std::max(alpha, best), beta, nullptr)
                    : action_probability(game, ordered, path, depth, alpha, std::min(beta, best), nullptr);
      } catch (...) {
        line_hash_ = line_before;
        throw;
      }
      line_hash_ = line_before;
      if (attacker_node ? value > best : value < best) {
        best = value;
        best_code = ordered.code;
      }
      if (attacker_node ? best >= beta : best <= alpha)
        break;
    }
    if (line_transplant_) {
      if (attacker_node)
        line_proofs_.put(line_hash_, best_code);
      else
        line_refutations_.put(line_hash_, best_code);
    }
    ProbBounds bounds;
    if (best <= alpha0) {
      bounds.lo = 0.0f;
      bounds.hi = static_cast<float>(best);
    } else if (best >= beta0) {
      bounds.lo = static_cast<float>(best);
      bounds.hi = 1.0f;
    } else {
      bounds.lo = bounds.hi = static_cast<float>(best);
    }
    if (prob_memo_.size() >= memo_cap_ &&
        prob_memo_.find(key) == prob_memo_.end()) {
      ++stats_.memo_flushes;
      prob_memo_.clear();
    }
    auto slot = prob_memo_.find(key);
    if (slot == prob_memo_.end()) {
      prob_memo_.emplace(key, bounds);
    } else {
      slot->second.lo = std::max(slot->second.lo, bounds.lo);
      slot->second.hi = std::min(slot->second.hi, bounds.hi);
      if (slot->second.lo > slot->second.hi)
        slot->second.lo = slot->second.hi = bounds.lo;
    }
    return best;
  }

  // Window (alpha, beta): values inside are exact; a result <= alpha is an
  // upper bound, >= beta a lower bound. A threshold query uses
  // (T - eps, T): "can the attacker force a win with probability >= T?"
  // prunes like the proof search (a defender reply or a set of reveals that
  // pushes the mean below T ends the node).
  NearMateResult near_mate(const Game &input, bool root_exact, double alpha,
                           double beta) {
    max_cache_states_ = 0;
    prob_memo_.clear();
    alpha = clamp01(alpha);
    beta = std::min(beta, 1.0 + 1e-9);
    if (beta <= alpha)
      throw std::invalid_argument("near_mate window requires alpha < beta");
    Game game = begin_search(input);
    NearMateResult result;
    result.attacker = attacker_;
    result.depth = depth_;
    if (game.current_player() != attacker_ || game.is_game_over() ||
        depth_ <= 0) {
      // A defender-to-move root is the minimum over its replies; finished
      // games and an exhausted depth take the same terminal/depth rules as
      // every other node.
      try {
        DepthPath path(path_reserve_capacity(depth_));
        result.value = win_probability(game, path, depth_, alpha, beta);
        result.complete = true;
      } catch (const SearchLimitExceeded &exc) {
        result.unknown_reason = exc.what();
      }
    } else {
      try {
        DepthPath path(path_reserve_capacity(depth_));
        std::vector<OrderedAction> actions = proof_ordered_actions(game);
        filter_probe_actions(true, actions);
        if (near_required_root_ != UINT64_MAX) {
          std::vector<OrderedAction> only;
          for (const OrderedAction &ordered : actions)
            if (ordered.code == near_required_root_)
              only.push_back(ordered);
          if (only.empty())
            throw std::invalid_argument("required_root_action is not legal");
          actions.swap(only);
        }
        apply_order_hints(state_key(game, true).board_hash(), true, actions);
        prefer_line_move(true, actions);
        double best = 0.0;
        std::vector<NearMateReveal> best_log;
        for (const OrderedAction &ordered : actions) {
          std::vector<NearMateReveal> log;
          const double action_alpha = root_exact ? alpha : std::max(alpha, best);
          const uint64_t line_before = line_hash_;
          line_hash_ = mix_line_hash(line_before, ordered.code);
          double value;
          try {
            value = action_probability(game, ordered, path, depth_, action_alpha, beta, &log);
          } catch (...) {
            line_hash_ = line_before;
            throw;
          }
          line_hash_ = line_before;
          NearMateRootAction entry;
          entry.action_code = ordered.code;
          entry.value = value;
          if (value <= action_alpha) {
            entry.lower = 0.0;
            entry.upper = value;
          } else if (value >= beta) {
            entry.lower = value;
            entry.upper = 1.0;
          } else {
            entry.lower = entry.upper = value;
          }
          result.root_actions.push_back(entry);
          if (value > best || !result.has_best_action) {
            best = value;
            result.has_best_action = true;
            result.best_action = ordered.code;
            best_log = std::move(log);
          }
          if (best >= beta)
            break;
        }
        result.value = best;
        result.best_action_reveals = std::move(best_log);
        result.complete = true;
        if (line_transplant_ && result.has_best_action)
          line_proofs_.put(line_hash_, result.best_action);
      } catch (const SearchLimitExceeded &exc) {
        result.unknown_reason = exc.what();
        // Root actions evaluated so far keep their values: the best of them
        // is still a sound lower bound.
        for (const NearMateRootAction &entry : result.root_actions)
          if (entry.lower > result.value) {
            result.value = entry.lower;
            result.best_action = entry.action_code;
            result.has_best_action = true;
          }
      }
    }
    verify_reveal_state(game);
    stats_.elapsed_ms = limits_.elapsed_ms();
    result.memoized_states = prob_memo_.size();
    result.stats = stats_;
    return result;
  }

  template <typename Candidate, typename CodeAccessor>
  void prefer_candidate_action_by(std::vector<Candidate> &actions, int depth,
                                  CodeAccessor code) const {
    const int index = depth_ - depth;
    if (index < 0 ||
        index >= static_cast<int>(preferred_attacker_actions_.size()))
      return;
    const uint64_t preferred = preferred_attacker_actions_[index];
    const auto it =
        std::find_if(actions.begin(), actions.end(), [&](const auto &action) {
          return code(action) == preferred;
        });
    if (it != actions.end())
      std::rotate(actions.begin(), it, it + 1);
  }

  void prefer_candidate_action(std::vector<OrderedAction> &actions,
                               int depth) const {
    prefer_candidate_action_by(
        actions, depth, [](const auto &action) { return action.code; });
  }

  static int attacker_take_score(const Game &game, const Action &action) {
    const PlayerState &player = game.board.players[game.current_player()];
    std::array<int, 6> after_gems = {0};
    for (int color = 0; color < 6; ++color) {
      const int take = color < 5 ? action.take[color] : 0;
      after_gems[color] = static_cast<int>(player.gems[color]) + take -
                          action.return_gems[color];
    }

    int best = 0;
    for (int level = 0; level < 3; ++level) {
      for (int slot = 0; slot < Board::CARDS_PER_LEVEL; ++slot) {
        const int card_id = game.board.visible[level][slot];
        if (is_valid_card_id(card_id))
          best = std::max(best, attacker_take_score_for_card(
                                    player, after_gems, get_card(card_id)));
      }
    }
    for (int slot = 0; slot < Board::MAX_RESERVED; ++slot) {
      const int card_id = player.reserved[slot];
      if (is_valid_card_id(card_id))
        best = std::max(best, attacker_take_score_for_card(player, after_gems,
                                                           get_card(card_id)));
    }
    return best;
  }

  static int attacker_take_score_for_card(const PlayerState &player,
                                          const std::array<int, 6> &after_gems,
                                          const Card &card) {
    const int before_gap = card_payment_gap(player, player.gems, card);
    const int after_gap = card_payment_gap(player, after_gems, card);
    return card.points * 1000 + (before_gap - after_gap) * 100 - after_gap * 10;
  }

  template <typename Gems>
  static int card_payment_gap(const PlayerState &player, const Gems &gems,
                              const Card &card) {
    int shortage = 0;
    for (int color = 0; color < 5; ++color) {
      const int need = std::max(0, static_cast<int>(card.cost[color]) -
                                       static_cast<int>(player.bonuses[color]));
      shortage += std::max(0, need - static_cast<int>(gems[color]));
    }
    return std::max(0, shortage - static_cast<int>(gems[GOLD]));
  }

  static OrderedAction ordered_action(const Action &action, uint64_t code) {
    int rank = 9;
    switch (action.type) {
    case PURCHASE:
    case VISIT_NOBLE:
      rank = 0;
      break;
    case RESERVE_VISIBLE:
      rank = 1;
      break;
    case TAKE_DIFFERENT:
    case TAKE_SAME:
      rank = 2;
      break;
    default:
      break;
    }
    int points = 0;
    if (is_valid_card_id(action.card_id))
      points = get_card(action.card_id).points;
    return OrderedAction{rank, -points, code};
  }

  StateKey state_key(const Game &game, bool root_independent = false) const {
    CSPLENDOR_PERF_INC(SolverStateKeyCalls);
    const Board &board = game.board;
    CardSet unseen;
    CardSet acquired_hidden;
    uint64_t rule_position_hash = 0;
    if (reveal_state_.active()) {
      CSPLENDOR_PERF_INC(SolverRevealStateFastKeyReads);
#ifdef CSPLENDOR_VERIFY_REVEAL_SEARCH_STATE
      reveal_state_.verify_or_abort(board, hidden_catalog_);
#endif
      unseen = reveal_state_.remaining_all();
      acquired_hidden =
          root_independent ? CardSet{} : reveal_state_.acquired_hidden();
      rule_position_hash = reveal_state_.rule_hash();
    } else {
      unseen = hidden_catalog_.unseen_cards(board);
      acquired_hidden = root_independent
                            ? CardSet{}
                            : hidden_catalog_.acquired_hidden_cards(board);
      rule_position_hash = board.compute_set_deck_search_hash();
    }
    return StateKey{StateKeyCore{rule_position_hash, board.players[0].points,
                                 board.players[1].points,
                                 board.players[0].purchased_count,
                                 board.players[1].purchased_count,
                                 board.final_round, board.winner},
                    unseen.low,
                    unseen.high,
                    acquired_hidden.low,
                    acquired_hidden.high,
                    board.players[0].reserved_count,
                    board.players[1].reserved_count};
  }

  bool collect_frontier_action(
      Game &game, const OrderedAction &ordered, int depth,
      bool preserve_child_depth, size_t edge_limit,
      std::vector<RevealVerifiedFrontierEdge> &action_edges) {
    const int current_player = game.current_player();
    bool all_children_proven = true;
    const bool completed =
        for_each_proof_outcome(game, ordered, [&](int reveal_card) {
          const int next_depth =
              preserve_child_depth ? depth
                                   : child_depth(depth, current_player, game);
          DepthPath child_path(path_reserve_capacity(next_depth));
          const ForceStatus child_status =
              forced_win(game, child_path, next_depth, false, false);
          if (child_status != ForceStatus::PROVEN) {
            all_children_proven = false;
            return false;
          }
          if (edge_limit && action_edges.size() >= edge_limit)
            throw ProofDagBuildAborted("frontier edge limit exceeded");
          action_edges.push_back(RevealVerifiedFrontierEdge{
              ordered.code, reveal_card, next_depth, game.clone_light()});
          return true;
        });
    return completed && !action_edges.empty() && all_children_proven;
  }

  void expand_frontier_node(
      Game &game, int depth, size_t edge_limit,
      std::vector<RevealVerifiedFrontierEdge> &frontier_edges) {
    const DepthStateKey key{state_key(game), depth};
    CSPLENDOR_PERF_TT_PROBE_SCOPE(frontier_memo_probe);
    const Entry *found = memo_.find(key);
    CSPLENDOR_PERF_TT_PROBE_FINISH(frontier_memo_probe);
    if (found != nullptr)
      CSPLENDOR_PERF_INC(SolverTtHits);
    const bool preserve_child_depth = can_resolve_final_round(game);
    const Entry entry = found == nullptr ? Entry{} : *found;
    bool proven = found != nullptr && entry.status() == ForceStatus::PROVEN;
    if (!proven && preserve_child_depth) {
      // Decided by the direct rule before the table: no entry to look up.
      ForceStatus direct = ForceStatus::UNKNOWN;
      proven = resolve_final_round_direct(game, direct, false) &&
               direct == ForceStatus::PROVEN;
    }
    if (!proven)
      throw ProofDagBuildAborted(
          "frontier references an unmaterialized proof state");
    const int current_player = game.current_player();
    std::vector<OrderedAction> actions = proof_ordered_actions(game);

    if (current_player == attacker_ && entry.has_action()) {
      actions = forced_attacker_actions(game, actions, depth, true);
      actions.erase(std::remove_if(actions.begin(), actions.end(),
                                   [&](const OrderedAction &ordered) {
                                     return ordered.code != entry.action_code();
                                   }),
                    actions.end());
    }

    bool expanded = false;
    for (const OrderedAction &ordered : actions) {
      std::vector<RevealVerifiedFrontierEdge> action_edges;
      if (edge_limit && frontier_edges.size() >= edge_limit)
        throw ProofDagBuildAborted("frontier edge limit exceeded");
      const size_t remaining_limit =
          edge_limit ? edge_limit - frontier_edges.size() : 0;
      const bool action_proven =
          collect_frontier_action(game, ordered, depth, preserve_child_depth,
                                  remaining_limit, action_edges);
      if (current_player == attacker_ && !action_proven)
        continue;
      if (!action_proven)
        throw ProofDagBuildAborted(
            "frontier reveal refinement failed for a defender response");
      if (edge_limit &&
          frontier_edges.size() + action_edges.size() > edge_limit) {
        throw ProofDagBuildAborted("frontier edge limit exceeded");
      }
      frontier_edges.insert(frontier_edges.end(),
                            std::make_move_iterator(action_edges.begin()),
                            std::make_move_iterator(action_edges.end()));
      expanded = true;
      if (current_player == attacker_)
        break;
    }
    if (!expanded)
      throw ProofDagBuildAborted(
          "frontier could not select a replayable proven action");
  }

  RevealVerifiedProofDag build_proof_dag() {
    RevealVerifiedProofDag dag;
    dag.requested = true;
    exact_memo_.clear();
    proof_node_ids_.clear();
    proof_terminal_node_ids_.clear();
    proof_builder_.reset();
    const RevealVerifiedSearchStats search_stats = stats_;
    try {
      Game game = root_.clone_light();
      reveal_state_ = root_reveal_state_;
      dag.root = build_proof_node(game, depth_);
      reveal_state_ = root_reveal_state_;
      validate_proof_dag(game, depth_, dag.root);
      dag.complete = true;
      dag.validated = true;
      dag.nodes = proof_builder_.release_nodes();
    } catch (const ProofDagBuildAborted &exc) {
      dag.omitted_reason = exc.what();
      proof_builder_.reset();
      proof_node_ids_.clear();
      proof_terminal_node_ids_.clear();
    } catch (const SearchLimitExceeded &exc) {
      dag.omitted_reason = exc.what();
      proof_builder_.reset();
      proof_node_ids_.clear();
      proof_terminal_node_ids_.clear();
    }
    stats_ = search_stats;
    return dag;
  }

  void validate_proof_dag(Game &game, int depth, size_t root_id) {
    std::unordered_map<size_t, DepthStateKey> seen;
    validate_proof_dag_node(game, depth, root_id, seen);
  }

  void
  validate_proof_dag_node(Game &game, int depth, size_t node_id,
                          std::unordered_map<size_t, DepthStateKey> &seen) {
    if (node_id >= proof_builder_.node_count())
      throw ProofDagBuildAborted("proof DAG validation found invalid node id");
    const DepthStateKey key{state_key(game), depth};
    const auto known = seen.find(node_id);
    if (known != seen.end()) {
      if (!(known->second == key))
        throw ProofDagBuildAborted(
            "proof DAG validation found inconsistent shared node state");
      return;
    }
    seen.emplace(node_id, key);

    const RevealVerifiedProofNode &node = proof_builder_.nodes()[node_id];
    validate_proof_node_summary(game, depth, node);
    if (game.is_game_over()) {
      if (!node.children.empty())
        throw ProofDagBuildAborted(
            "proof DAG validation found terminal node with children");
      return;
    }

    const bool preserve_child_depth = node.kind == "final_round_summary";
    for (const RevealVerifiedProofEdge &edge : node.children) {
      validate_proof_edge(game, depth, edge, preserve_child_depth, seen);
    }
  }

  void validate_proof_node_summary(const Game &game, int depth,
                                   const RevealVerifiedProofNode &node) const {
    if (node.depth != depth || node.player != game.current_player() ||
        node.winner != game.winner() ||
        node.waiting_noble != game.board.waiting_noble ||
        node.waiting_return != game.board.waiting_return ||
        node.scores[0] != static_cast<int>(game.board.players[0].points) ||
        node.scores[1] != static_cast<int>(game.board.players[1].points)) {
      std::ostringstream message;
      message << "proof DAG validation found node summary mismatch"
              << " id=" << node.id << " expected_depth=" << depth
              << " actual_depth=" << node.depth
              << " expected_player=" << game.current_player()
              << " actual_player=" << node.player
              << " expected_winner=" << game.winner()
              << " actual_winner=" << node.winner
              << " expected_waiting=" << game.board.waiting_noble
              << " actual_waiting=" << node.waiting_noble << " expected_scores="
              << static_cast<int>(game.board.players[0].points) << ","
              << static_cast<int>(game.board.players[1].points)
              << " actual_scores=" << node.scores[0] << "," << node.scores[1];
      throw ProofDagBuildAborted(message.str());
    }
  }

  void validate_proof_edge(Game &game, int depth,
                           const RevealVerifiedProofEdge &edge,
                           bool preserve_child_depth,
                           std::unordered_map<size_t, DepthStateKey> &seen) {
    if (edge.oracle_card >= 0 || edge.oracle_reserve ||
        edge.oracle_reserve_card >= 0 || edge.oracle_return_color >= 0) {
      throw ProofDagBuildAborted(
          "proof DAG validation found non-replayable oracle edge");
    }
    const std::vector<uint64_t> legal_codes = game.legal_action_codes();
    if (std::find(legal_codes.begin(), legal_codes.end(), edge.action_code) ==
        legal_codes.end()) {
      throw ProofDagBuildAborted(
          "proof DAG validation found illegal action edge");
    }

    const int current_player = game.current_player();
    ScopedBranchRollback rollback(*this, game);
    rollback.mark_mutated();
    const Action action = Action::unpack(edge.action_code);
    bool applied = false;
    if (action.type == RESERVE_DECK) {
      if (edge.reveal_card < 0)
        throw ProofDagBuildAborted(
            "proof DAG validation found deck reserve without reveal card");
      applied = apply_deck_reserve_outcome(game, action, edge.reveal_card);
    } else {
      const int level = visible_refill_level(action);
      if (level >= 0 && !game.board.decks[level].empty()) {
        const int slot = visible_refill_slot(game.board, action);
        if (edge.reveal_card < 0)
          throw ProofDagBuildAborted(
              "proof DAG validation found visible refill without reveal card");
        applied = apply_visible_refill_outcome(game, action, level, slot,
                                               edge.reveal_card);
      } else {
        if (edge.reveal_card >= 0)
          throw ProofDagBuildAborted(
              "proof DAG validation found unexpected reveal card");
        applied = apply_action_code_tracked(game, edge.action_code);
      }
    }
    if (!applied) {
      throw ProofDagBuildAborted(
          "proof DAG validation could not replay edge transition");
    }
    const int next_depth = preserve_child_depth
                               ? depth
                               : child_depth(depth, current_player, game);
    validate_proof_dag_node(game, next_depth, edge.child, seen);
  }

  void append_proof_edge(size_t id, const OrderedAction &ordered,
                         int reveal_card, size_t child) {
    proof_builder_.append_edge(
        id, RevealVerifiedProofEdge{
                ordered.code, reveal_card, ordered.oracle_card,
                ordered.oracle_reserve, ordered.oracle_reserve_card,
                ordered.oracle_return_color, ordered.oracle_gold_as, child});
  }

  size_t build_terminal_proof_node(const Game &game, int depth) {
    const DepthStateKey key{state_key(game), depth};
    auto known = proof_terminal_node_ids_.find(key);
    if (known != proof_terminal_node_ids_.end())
      return known->second;
    const size_t id = proof_builder_.node_count();
    proof_terminal_node_ids_[key] = id;
    proof_builder_.append_node(make_proof_node(id, game, depth));
    proof_builder_.nodes()[id].kind = "terminal";
    proof_builder_.nodes()[id].resolution =
        game.winner() == attacker_ ? "attacker_win" : "non_attacker_win";
    return id;
  }

  // The remaining decisions of the last final-round turn (a token return,
  // then possibly a noble choice) followed to the end of the game, as
  // resolve_final_round_pending decides them.
  std::pair<size_t, bool> build_final_round_pending_proof_node(Game &game,
                                                               int depth) {
    const size_t id = proof_builder_.node_count();
    proof_builder_.append_node(make_proof_node(id, game, depth));
    const int current_player = game.current_player();
    const std::vector<OrderedAction> actions = proof_ordered_actions(game);
    bool proven = current_player != attacker_;
    bool expanded = false;
    for (const OrderedAction &ordered : actions) {
      ScopedBranchRollback rollback(*this, game);
      rollback.mark_mutated();
      if (!apply_action_code_tracked(game, ordered.code))
        continue;
      const int next_depth = child_depth(depth, current_player, game);
      size_t child = 0;
      bool child_proven = false;
      if (has_pending_decision(game)) {
        std::tie(child, child_proven) =
            build_final_round_pending_proof_node(game, next_depth);
      } else {
        if (!game.is_game_over())
          throw ProofDagBuildAborted(
              "final round decision did not reach terminal state");
        child_proven = game.winner() == attacker_;
        child = build_proof_node(game, next_depth);
      }
      if (current_player == attacker_) {
        if (!child_proven)
          continue;
        append_proof_edge(id, ordered, -1, child);
        expanded = true;
        proven = true;
        break;
      }
      append_proof_edge(id, ordered, -1, child);
      expanded = true;
      proven = proven && child_proven;
    }
    return {id, expanded && proven};
  }

  void expand_final_round_proof_summary(Game &game, int depth, size_t id) {
    if (!can_resolve_final_round(game))
      throw ProofDagBuildAborted(
          "proof DAG cannot expand non-final-round summary");
    proof_builder_.nodes()[id].kind = "final_round_summary";
    const int current_player = game.current_player();
    const std::vector<OrderedAction> actions = proof_ordered_actions(game);
    bool proven = current_player != attacker_;
    bool expanded = false;
    for (const OrderedAction &ordered : actions) {
      std::vector<std::pair<int, size_t>> edges;
      bool action_proven = true;
      const bool completed =
          for_each_proof_outcome(game, ordered, [&](int reveal) {
            size_t child = 0;
            bool child_proven = false;
            if (has_pending_decision(game)) {
              std::tie(child, child_proven) =
                  build_final_round_pending_proof_node(game, depth);
            } else {
              if (!game.is_game_over())
                throw ProofDagBuildAborted(
                    "final round action did not reach terminal state");
              child_proven = game.winner() == attacker_;
              child = build_proof_node(game, depth);
            }
            edges.push_back({reveal, child});
            action_proven = action_proven && child_proven;
            return true;
          });
      action_proven = completed && !edges.empty() && action_proven;
      if (current_player == attacker_ && !action_proven)
        continue;
      for (const auto &[reveal, child] : edges)
        append_proof_edge(id, ordered, reveal, child);
      expanded = true;
      if (current_player == attacker_) {
        proven = true;
        break;
      }
      proven = proven && action_proven;
    }
    if (!expanded || !proven)
      throw ProofDagBuildAborted(
          "final round summary could not be expanded as proof");
  }

  size_t build_proof_node(Game &game, int depth) {
    if (game.is_game_over())
      return build_terminal_proof_node(game, depth);
    const DepthStateKey key{state_key(game), depth};
    auto known = proof_node_ids_.find(key);
    if (known != proof_node_ids_.end())
      return known->second;
    const size_t id = proof_builder_.node_count();
    proof_node_ids_[key] = id;
    proof_builder_.append_node(make_proof_node(id, game, depth));
    if (can_resolve_final_round(game) &&
        !attacker_moves_fixed(game, depth, id == 0)) {
      // Decided by the direct rule before the table: no entry to look up.
      ForceStatus direct = ForceStatus::UNKNOWN;
      if (resolve_final_round_direct(game, direct, false)) {
        if (direct != ForceStatus::PROVEN)
          throw ProofDagBuildAborted("proof DAG reveal refinement failed");
        expand_final_round_proof_summary(game, depth, id);
        return id;
      }
    }
    CSPLENDOR_PERF_TT_PROBE_SCOPE(proof_memo_probe);
    const Entry *found = memo_.find(key);
    CSPLENDOR_PERF_TT_PROBE_FINISH(proof_memo_probe);
    if (found != nullptr)
      CSPLENDOR_PERF_INC(SolverTtHits);
    if (found == nullptr || found->status() != ForceStatus::PROVEN) {
      DepthPath path(path_reserve_capacity(depth));
      const ForceStatus refined = forced_win(game, path, depth, false, id == 0);
      if (refined != ForceStatus::PROVEN)
        throw ProofDagBuildAborted("proof DAG reveal refinement failed");
      CSPLENDOR_PERF_TT_PROBE_SCOPE(refined_proof_memo_probe);
      found = memo_.find(key);
      CSPLENDOR_PERF_TT_PROBE_FINISH(refined_proof_memo_probe);
      if (found != nullptr)
        CSPLENDOR_PERF_INC(SolverTtHits);
    }
    if (found == nullptr || found->status() != ForceStatus::PROVEN) {
      throw ProofDagBuildAborted("proof DAG references unmaterialized subtree");
    }
    const Entry entry = *found;
    if (!entry.has_action() && can_resolve_final_round(game)) {
      expand_final_round_proof_summary(game, depth, id);
      return id;
    }
    // A defender node proven by the last-reply cut has no action either: its
    // replies are enumerated below and each child is proven on its own.

    std::vector<OrderedAction> actions = proof_ordered_actions(game);
    if (game.current_player() == attacker_) {
      actions = forced_attacker_actions(game, actions, depth, id == 0);
      actions.erase(std::remove_if(actions.begin(), actions.end(),
                                   [&](const OrderedAction &ordered) {
                                     return ordered.code != entry.action_code();
                                   }),
                    actions.end());
    }
    const int current_player = game.current_player();
    for (const OrderedAction &ordered : actions) {
      for_each_proof_outcome(game, ordered, [&](int reveal_card) {
        const int next_depth = child_depth(depth, current_player, game);
        const size_t child = build_proof_node(game, next_depth);
        append_proof_edge(id, ordered, reveal_card, child);
        return true;
      });
    }
    return id;
  }

  static RevealVerifiedProofNode make_proof_node(size_t id, const Game &game,
                                                 int depth) {
    RevealVerifiedProofNode node;
    node.id = id;
    node.player = game.current_player();
    node.depth = depth;
    node.scores = {static_cast<int>(game.board.players[0].points),
                   static_cast<int>(game.board.players[1].points)};
    node.winner = game.winner();
    node.waiting_noble = game.board.waiting_noble;
    node.waiting_return = game.board.waiting_return;
    for (uint8_t noble_id : game.board.nobles)
      node.nobles.push_back(static_cast<int>(noble_id));
    for (int player = 0; player < Board::NUM_PLAYERS; ++player) {
      for (uint8_t noble_id : game.board.players[player].acquired_nobles)
        node.acquired_nobles[player].push_back(static_cast<int>(noble_id));
    }
    return node;
  }

  std::vector<RevealVerifiedLineEntry>
  principal_line(bool exact_refinement = false) {
    ScopedRevealStateRestore restore_state(*this);
    Game game = root_.clone_light();
    reveal_state_ = root_reveal_state_;
    if (shared_ != nullptr)
      return exact_refinement
                 ? principal_line_from_memo(game, true, shared_->exact)
                 : principal_line_from_memo(game, false, shared_->blank);
    if (exact_refinement)
      return principal_line_from_memo(game, true, exact_memo_);
    return principal_line_from_memo(game, false, memo_);
  }

  template <typename MemoType>
  std::vector<RevealVerifiedLineEntry>
  principal_line_from_memo(Game &game, bool exact_refinement, MemoType &memo) {
    std::vector<RevealVerifiedLineEntry> line;
    CSPLENDOR_PERF_INC(SolverTemporarySetAllocations);
    std::unordered_set<DepthStateKey, DepthStateKeyHash> seen;
    int depth = depth_;
    // True right after a defender node proven by the last-reply cut: its
    // replies were never searched, so the attacker node below has no entry.
    bool behind_cut = false;
    for (int ply = 0; ply < 200 && depth >= 0; ++ply) {
      if (game.is_game_over())
        break;
      const StateKey state = state_key(game, exact_refinement);
      const DepthStateKey seen_key{state, depth};
      if (seen.find(seen_key) != seen.end())
        break;
      seen.insert(seen_key);
      const typename MemoType::key_type key{state, depth};
      CSPLENDOR_PERF_TT_PROBE_SCOPE(line_memo_probe);
      const auto *hit = memo.find(key);
      CSPLENDOR_PERF_TT_PROBE_FINISH(line_memo_probe);
      if (hit != nullptr)
        CSPLENDOR_PERF_INC(SolverTtHits);
      typename MemoType::mapped_type entry;
      bool found = hit != nullptr;
      if (found) {
        entry = *hit;
      } else if (behind_cut) {
        // Search the skipped attacker node into a scratch table (a few
        // nodes), leaving the table, its recency order and the statistics as
        // the search left them.
        typename MemoType::serial_table scratch;
        const RevealVerifiedSearchStats saved_stats = stats_;
        bool searched = true;
        try {
          DepthPath path(path_reserve_capacity(depth));
          forced_win_with_memo(game, path, depth, exact_refinement, false,
                               scratch);
        } catch (const SearchLimitExceeded &) {
          searched = false;
        }
        stats_ = saved_stats;
        if (!searched)
          break;
        const auto *scratch_hit = scratch.find(key);
        found = scratch_hit != nullptr;
        if (found)
          entry = *scratch_hit;
      }
      behind_cut = false;
      if (!found)
        break;
      const int current_player = game.current_player();
      uint64_t code = 0;
      int reveal_card = -1;
      size_t action_count = 0;
      if (entry.has_action()) {
        if (!entry.replayable())
          break;
        code = entry.action_code();
        reveal_card = entry.reveal_card();
        action_count = entry.action_count_deferred()
                           ? full_reply_count(game, exact_refinement)
                           : entry.action_count();
      } else {
        // Proven by the last-reply cut (doc/mate_usage.md): follow the first
        // ordinary reply, revealing the top of the deck in the exact search.
        if (entry.status() != ForceStatus::PROVEN ||
            current_player == attacker_ || can_resolve_final_round(game))
          break;
        const std::vector<OrderedAction> actions = proof_ordered_actions(game);
        if (actions.empty())
          break;
        code = actions.front().code;
        if (exact_refinement)
          reveal_card =
              final_round_representative_reveal(game, Action::unpack(code));
        action_count = actions.size();
        behind_cut = true;
      }
      const Action action = Action::unpack(code);
      bool applied = false;
      if (action.type == RESERVE_DECK && reveal_card >= 0) {
        applied = apply_deck_reserve_outcome(game, action, reveal_card);
      } else if (reveal_card >= 0 && visible_refill_level(action) >= 0) {
        const int level = visible_refill_level(action);
        const int slot = visible_refill_slot(game.board, action);
        applied = apply_visible_refill_outcome(game, action, level, slot,
                                               reveal_card);
      } else {
        applied = apply_action_code_tracked(game, code);
      }
      if (!applied)
        break;
      line.push_back(RevealVerifiedLineEntry{code, reveal_card, action_count});
      depth = child_depth(depth, current_player, game);
    }
    return line;
  }

  void check_limits() {
    limits_.check(stats_.nodes);
    if (split_worker_)
      shared_->growth.safepoint(); // holds no pointer into the tables here
  }
};

RevealVerifiedSolver::RevealVerifiedSolver(
    int attacker, int depth, uint64_t max_nodes, double time_limit_seconds,
    std::vector<uint64_t> preferred_attacker_actions, bool include_proof_dag,
    size_t proof_dag_node_limit, size_t proof_dag_edge_limit,
    uint64_t required_root_action, bool strict_preferred_attacker_actions,
    size_t strict_preferred_attacker_prefix, bool exhaustive_attacker_actions,
    bool exact_reveal_search,
    std::shared_ptr<RevealSearchCancellationToken> cancellation_token)
    : impl_(std::make_unique<Impl>(
          attacker, depth, max_nodes, time_limit_seconds,
          std::move(preferred_attacker_actions), include_proof_dag,
          proof_dag_node_limit, proof_dag_edge_limit, required_root_action,
          strict_preferred_attacker_actions, strict_preferred_attacker_prefix,
          exhaustive_attacker_actions, exact_reveal_search,
          std::move(cancellation_token))) {}

RevealVerifiedSolver::~RevealVerifiedSolver() = default;

RevealVerifiedSolver::RevealVerifiedSolver(const RevealVerifiedSolver &other)
    : impl_(std::make_unique<Impl>(*other.impl_)) {}

RevealVerifiedSolver &
RevealVerifiedSolver::operator=(const RevealVerifiedSolver &other) {
  if (this != &other)
    impl_ = std::make_unique<Impl>(*other.impl_);
  return *this;
}

RevealVerifiedSolver::RevealVerifiedSolver(RevealVerifiedSolver &&) noexcept =
    default;

RevealVerifiedSolver &
RevealVerifiedSolver::operator=(RevealVerifiedSolver &&) noexcept = default;

RevealVerifiedSearchResult RevealVerifiedSolver::solve(const Game &input) {
  return impl_->solve(input);
}

RevealVerifiedSearchResult RevealVerifiedSolver::solve_reusing_exact_cache(
    const Game &input, int depth, uint64_t max_nodes, double time_limit_seconds,
    std::vector<uint64_t> preferred_attacker_actions,
    std::shared_ptr<RevealSearchCancellationToken> cancellation_token,
    size_t max_cache_states) {
  return impl_->solve_reusing_exact_cache(
      input, depth, max_nodes, time_limit_seconds,
      std::move(preferred_attacker_actions), std::move(cancellation_token),
      max_cache_states);
}

NearMateResult RevealVerifiedSolver::near_mate(const Game &input, bool root_exact,
                                               double alpha, double beta,
                                               uint64_t required_root_action) {
  return impl_->near_mate_public(input, root_exact, alpha, beta,
                                 required_root_action);
}

void RevealVerifiedSolver::set_line_transplant(bool enabled) {
  impl_->set_line_transplant(enabled);
}

void RevealVerifiedSolver::set_jobs(unsigned jobs) { impl_->set_jobs(jobs); }

void RevealVerifiedSolver::set_max_memo_states(size_t limit) {
  impl_->set_max_memo_states(limit);
}

void RevealVerifiedSolver::set_no_take_probe(bool enabled) {
  impl_->set_no_take_probe(enabled);
}

void RevealVerifiedSolver::set_order_hints(
    std::shared_ptr<const PositionOrderHints> hints,
    int attacker_restrict_top_k) {
  impl_->set_order_hints(std::move(hints), attacker_restrict_top_k);
}

void RevealVerifiedSolver::clear_exact_cache() { impl_->clear_exact_cache(); }

void RevealVerifiedSolver::trim_exact_cache(size_t max_cache_states) {
  impl_->trim_exact_cache(max_cache_states);
}

size_t RevealVerifiedSolver::exact_cache_size() const noexcept {
  return impl_->exact_cache_size();
}

RevealVerifiedFrontierResult
RevealVerifiedSolver::split_root(const Game &input, size_t edge_limit) {
  return impl_->split_root(input, edge_limit);
}

RevealVerifiedFrontierResult
RevealVerifiedSolver::expand_frontier(const Game &input, size_t edge_limit) {
  return impl_->expand_frontier(input, edge_limit);
}
