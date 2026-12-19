#include "bindings.h"
#include "card_data.h"
#include "game.h"
#include "reveal_verified_solver.h"
#include "exact_mate_search.h"
#include "near_mate_probe.h"
#include "parallel_mate_solver.h"
#include "root_mate_probe.h"
#include "solver_memory_budget.h"
#include "visible_only_solver.h"
#include <pybind11/numpy.h>
#include <pybind11/stl.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <map>
#include <optional>
#include <sstream>

namespace {
struct MateOrderHintsHandle {
  std::shared_ptr<const PositionOrderHints> table;
  int attacker_restrict_top_k = 0;
};
} // namespace
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace py = pybind11;

namespace {

constexpr size_t kProofDagCardMaskBytes = (CARD_COUNT + 7) / 8;

std::string proof_dag_card_mask_hex(const std::vector<int> &cards) {
  std::array<uint8_t, kProofDagCardMaskBytes> mask = {0};
  for (int card : cards) {
    if (card < 0 || card >= CARD_COUNT)
      continue;
    mask[static_cast<size_t>(card) / 8] |=
        static_cast<uint8_t>(1u << (static_cast<size_t>(card) % 8));
  }

  std::ostringstream out;
  out << std::hex << std::setfill('0');
  for (uint8_t byte : mask)
    out << std::setw(2) << static_cast<int>(byte);
  return out.str();
}

std::string proof_dag_action_key(const RevealVerifiedProofEdge &edge) {
  std::ostringstream out;
  out << edge.action_code << "|" << edge.oracle_card << "|"
      << edge.oracle_reserve << "|" << edge.oracle_reserve_card << "|"
      << edge.oracle_return_color;
  for (uint8_t value : edge.oracle_gold_as)
    out << "|" << static_cast<int>(value);
  return out.str();
}

size_t intern_proof_dag_string(std::map<std::string, size_t> &ids,
                               py::list &values,
                               const std::string &value) {
  auto known = ids.find(value);
  if (known != ids.end())
    return known->second;
  const size_t index = ids.size();
  ids.emplace(value, index);
  values.append(value);
  return index;
}

size_t intern_proof_dag_action(
    std::unordered_map<std::string, size_t> &ids, py::list &actions,
    const RevealVerifiedProofEdge &edge) {
  const std::string key = proof_dag_action_key(edge);
  auto known = ids.find(key);
  if (known != ids.end())
    return known->second;
  const size_t index = ids.size();
  ids.emplace(key, index);

  py::list gold_as;
  for (uint8_t value : edge.oracle_gold_as)
    gold_as.append(static_cast<int>(value));

  py::list item;
  item.append(edge.action_code);
  item.append(edge.oracle_card);
  item.append(edge.oracle_reserve ? 1 : 0);
  item.append(edge.oracle_reserve_card);
  item.append(edge.oracle_return_color);
  item.append(gold_as);
  actions.append(item);
  return index;
}

size_t intern_proof_dag_reveal_group(
    std::unordered_map<std::string, size_t> &ids, py::list &groups,
    std::vector<int> cards) {
  std::sort(cards.begin(), cards.end());
  cards.erase(std::unique(cards.begin(), cards.end()), cards.end());
  const std::string key = proof_dag_card_mask_hex(cards);
  auto known = ids.find(key);
  if (known != ids.end())
    return known->second;
  const size_t index = ids.size();
  ids.emplace(key, index);
  groups.append(key);
  return index;
}

py::dict proof_dag_to_py_v1(const RevealVerifiedProofDag &dag) {
  py::dict proof_dag;
  proof_dag["requested"] = dag.requested;
  proof_dag["complete"] = dag.complete;
  proof_dag["validated"] = dag.validated;
  proof_dag["omitted_reason"] =
      dag.omitted_reason.empty() ? py::none() : py::cast(dag.omitted_reason);
  proof_dag["root"] = dag.complete ? py::cast(dag.root) : py::none();
  py::list proof_nodes;
  for (const RevealVerifiedProofNode &node : dag.nodes) {
    py::dict item;
    item["id"] = node.id;
    item["player"] = node.player;
    item["depth"] = node.depth;
    item["kind"] = node.kind;
    item["scores"] = node.scores;
    item["winner"] = node.winner;
    item["waiting_noble"] = node.waiting_noble;
    item["waiting_return"] = node.waiting_return;
    item["nobles"] = node.nobles;
    item["acquired_nobles"] = node.acquired_nobles;
    item["resolution"] =
        node.resolution.empty() ? py::none() : py::cast(node.resolution);
    py::list children;
    for (const RevealVerifiedProofEdge &edge : node.children) {
      py::dict child;
      child["action_code"] = edge.action_code;
      child["reveal_card"] =
          edge.reveal_card < 0 ? py::none() : py::cast(edge.reveal_card);
      child["oracle_card"] =
          edge.oracle_card < 0 ? py::none() : py::cast(edge.oracle_card);
      child["oracle_reserve"] = edge.oracle_reserve;
      child["oracle_reserve_card"] =
          edge.oracle_reserve_card < 0 ? py::none()
                                       : py::cast(edge.oracle_reserve_card);
      child["oracle_return_color"] =
          edge.oracle_return_color < 0 ? py::none()
                                       : py::cast(edge.oracle_return_color);
      child["oracle_gold_as"] = edge.oracle_gold_as;
      child["child"] = edge.child;
      children.append(child);
    }
    item["children"] = children;
    proof_nodes.append(item);
  }
  proof_dag["nodes"] = proof_nodes;
  return proof_dag;
}

py::dict proof_dag_to_py_compact(const RevealVerifiedProofDag &dag) {
  py::dict compact;
  compact["format"] = "strategy_dag_compact_v1";
  compact["requested"] = dag.requested;
  compact["complete"] = dag.complete;
  compact["validated"] = dag.validated;
  compact["omitted_reason"] =
      dag.omitted_reason.empty() ? py::none() : py::cast(dag.omitted_reason);
  compact["root"] = dag.complete ? py::cast(dag.root) : py::none();
  compact["reveal_group_encoding"] = "card_bitset_le_hex_v1";

  compact["node_columns"] =
      py::make_tuple("id", "player", "depth", "kind", "resolution",
                     "edge_start", "edge_count");
  compact["edge_columns"] = py::make_tuple("action", "reveal_group", "child");
  compact["action_template_columns"] =
      py::make_tuple("action_code", "oracle_card", "oracle_reserve",
                     "oracle_reserve_card", "oracle_return_color",
                     "oracle_gold_as");

  py::list kind_strings;
  py::list resolution_strings;
  py::list action_templates;
  py::list reveal_groups;
  py::list nodes;
  py::list edges;
  std::map<std::string, size_t> kind_ids;
  std::map<std::string, size_t> resolution_ids;
  std::unordered_map<std::string, size_t> action_ids;
  std::unordered_map<std::string, size_t> reveal_group_ids;

  size_t edge_count = 0;
  for (const RevealVerifiedProofNode &node : dag.nodes) {
    const size_t edge_start = edge_count;
    struct LocalGroup {
      size_t action = 0;
      int reveal_group = -1;
      size_t child = 0;
      bool has_reveal = false;
      std::vector<int> reveal_cards;
    };

    std::vector<LocalGroup> groups;
    std::unordered_map<std::string, size_t> group_ids;
    for (const RevealVerifiedProofEdge &edge : node.children) {
      const size_t action_index =
          intern_proof_dag_action(action_ids, action_templates, edge);
      const bool has_reveal = edge.reveal_card >= 0;
      std::ostringstream key;
      key << action_index << "|" << edge.child << "|" << has_reveal;
      const std::string key_text = key.str();
      auto known = group_ids.find(key_text);
      if (known == group_ids.end()) {
        known = group_ids.emplace(key_text, groups.size()).first;
        groups.push_back(LocalGroup{action_index, -1, edge.child, has_reveal,
                                    {}});
      }
      if (has_reveal)
        groups[known->second].reveal_cards.push_back(edge.reveal_card);
    }

    for (LocalGroup &group : groups) {
      int reveal_group = -1;
      if (group.has_reveal) {
        reveal_group = static_cast<int>(intern_proof_dag_reveal_group(
            reveal_group_ids, reveal_groups, group.reveal_cards));
      }
      py::list item;
      item.append(group.action);
      item.append(reveal_group);
      item.append(group.child);
      edges.append(item);
      ++edge_count;
    }

    const int kind_index = static_cast<int>(
        intern_proof_dag_string(kind_ids, kind_strings, node.kind));
    const int resolution_index =
        node.resolution.empty()
            ? -1
            : static_cast<int>(intern_proof_dag_string(
                  resolution_ids, resolution_strings, node.resolution));
    py::list item;
    item.append(node.id);
    item.append(node.player);
    item.append(node.depth);
    item.append(kind_index);
    item.append(resolution_index);
    item.append(edge_start);
    item.append(edge_count - edge_start);
    nodes.append(item);
  }

  compact["kind_strings"] = kind_strings;
  compact["resolution_strings"] = resolution_strings;
  compact["action_templates"] = action_templates;
  compact["reveal_groups"] = reveal_groups;
  compact["nodes"] = nodes;
  compact["edges"] = edges;
  return compact;
}

py::object none_if_empty(const std::string &text) {
  return text.empty() ? py::none() : py::cast(text);
}

py::object none_if_negative(int value) { return value < 0 ? py::none() : py::cast(value); }

// The statistics of one search (doc/mate_usage.md), as every binding
// returns them.
py::dict search_stats_to_py(const RevealVerifiedSearchStats &stats) {
  py::dict out;
  out["nodes"] = stats.nodes;
  out["hint_lookups"] = stats.hint_lookups;
  out["hint_hits"] = stats.hint_hits;
  out["hint_restricted_nodes"] = stats.hint_restricted_nodes;
  out["line_order_hits"] = stats.line_order_hits;
  out["probe_dropped_actions"] = stats.probe_dropped_actions;
  out["memo_flushes"] = stats.memo_flushes;
  out["blank_cut_attempts"] = stats.blank_cut_attempts;
  out["blank_cut_proofs"] = stats.blank_cut_proofs;
  out["last_reply_cut_attempts"] = stats.last_reply_cut_attempts;
  out["last_reply_cut_proofs"] = stats.last_reply_cut_proofs;
  out["reach_cut_refutations"] = stats.reach_cut_refutations;
  out["memo_hits"] = stats.memo_hits;
  out["terminal_nodes"] = stats.terminal_nodes;
  out["legal_moves"] = stats.legal_moves;
  out["reveal_branches"] = stats.reveal_branches;
  out["final_round_reveal_collapses"] = stats.final_round_reveal_collapses;
  out["final_round_score_prunes"] = stats.final_round_score_prunes;
  out["final_round_direct_resolutions"] = stats.final_round_direct_resolutions;
  out["oracle_purchase_actions"] = stats.oracle_purchase_actions;
  out["oracle_reserve_actions"] = stats.oracle_reserve_actions;
  out["deck_reserve_candidates"] = stats.deck_reserve_candidates;
  out["deck_reserve_branches"] = stats.deck_reserve_branches;
  out["elapsed_ms"] = stats.elapsed_ms;
  return out;
}

py::list line_to_py(const std::vector<RevealVerifiedLineEntry> &line) {
  py::list out;
  for (const RevealVerifiedLineEntry &entry : line) {
    py::dict item;
    item["action_code"] = entry.action_code;
    item["reveal_card"] = entry.reveal_card < 0 ? py::none() : py::cast(entry.reveal_card);
    item["action_count"] = entry.action_count;
    out.append(item);
  }
  return out;
}

py::object certificate_to_py(const csplendor::PermanentNoMateCertificate &certificate) {
  if (certificate.kind.empty())
    return py::none();
  py::dict out;
  out["kind"] = certificate.kind;
  if (certificate.kind == "terminal_non_attacker_result") {
    out["winner"] = certificate.winner;
    return out;
  }
  out["current_score"] = certificate.current_score;
  out["maximum_additional_card_points"] = certificate.maximum_additional_card_points;
  out["maximum_additional_noble_points"] = certificate.maximum_additional_noble_points;
  out["score_ceiling"] = certificate.score_ceiling;
  out["win_threshold"] = csplendor::solver_internal::WIN_POINTS;
  return out;
}

// "mate", "unknown" or "no_mate" of one search.
const char *native_status(const RevealVerifiedSearchResult &search) {
  return search.proven ? "mate" : !search.unknown_reason.empty() ? "unknown" : "no_mate";
}

// The statistics of a sweep: the attempts' counters summed, elapsed_ms of
// the whole call; only nodes without an attempt.
py::dict sweep_stats_to_py(const csplendor::ExactMateSearchResult &result) {
  if (result.attempts.empty()) {
    py::dict out;
    out["nodes"] = 0;
    out["elapsed_ms"] = result.elapsed_ms;
    return out;
  }
  RevealVerifiedSearchStats total;
  for (const csplendor::ExactMateAttempt &attempt : result.attempts)
    add_search_stats(total, attempt.search.stats);
  total.elapsed_ms = result.elapsed_ms;
  return search_stats_to_py(total);
}

csplendor::ExactMateSearchConfig sweep_config(
    int attacker, int min_depth, int max_depth, uint64_t max_nodes, double time_limit_seconds,
    std::optional<uint64_t> required_root_action, std::vector<uint64_t> preferred_attacker_actions,
    unsigned jobs,
    std::shared_ptr<csplendor::solver_internal::RevealSearchCancellationToken> cancellation_token,
    const std::optional<MateOrderHintsHandle> &order_hints, bool line_transplant,
    bool no_take_probe, size_t max_memo_states) {
  csplendor::ExactMateSearchConfig config;
  config.attacker = attacker;
  config.min_depth = min_depth;
  config.max_depth = max_depth;
  config.max_nodes = max_nodes;
  config.time_limit_seconds = time_limit_seconds;
  config.required_root_action = required_root_action.value_or(UINT64_MAX);
  config.preferred_attacker_actions = std::move(preferred_attacker_actions);
  config.jobs = jobs;
  config.cancellation_token = std::move(cancellation_token);
  if (order_hints) {
    config.order_hints = order_hints->table;
    config.attacker_restrict_top_k = order_hints->attacker_restrict_top_k;
  }
  config.line_transplant = line_transplant;
  config.no_take_probe = no_take_probe;
  config.max_memo_states = max_memo_states;
  return config;
}

csplendor::ExactMateSearchResult run_sweep(
    const Game &game, const csplendor::ExactMateSearchConfig &config,
    csplendor::ExactMateSearchResult (*sweep)(const Game &, const csplendor::ExactMateSearchConfig &)) {
  // Detach the solver input before releasing the GIL (see
  // solve_reveal_verified_mate_cpp).
  Game input_snapshot = game.clone_light();
  py::gil_scoped_release release;
  return sweep(input_snapshot, config);
}

} // namespace

namespace csplendor::python {

void bind_solvers(py::module_ &m) {
  // doc/mate_usage.md「探索のメモリ予算」.
  m.def("available_memory_bytes", &csplendor::available_memory_bytes);
  // doc/mate_usage.md「並列の詰み探索」.
  m.def("physical_core_count", &csplendor::physical_core_count);
  m.def("default_mate_jobs", &csplendor::default_mate_jobs);
  m.def(
      "solver_memory_budget_bytes",
      [](std::optional<uint64_t> available_bytes) {
        return csplendor::solver_memory_budget_bytes(
            available_bytes ? *available_bytes : csplendor::available_memory_bytes());
      },
      py::arg("available_bytes") = py::none());
  m.def("resolve_max_memo_states", &csplendor::resolve_max_memo_states,
        py::arg("max_memo_states") = 0, py::arg("memory_budget_bytes") = 0);
  using csplendor::RootMateProbeConfig;
  using csplendor::RootMateProbeResult;
  py::class_<RootMateProbeConfig>(m, "RootMateProbeConfig")
      .def(py::init<>())
      .def_readwrite("enabled", &RootMateProbeConfig::enabled)
      .def_readwrite("oracle_hidden_reserve", &RootMateProbeConfig::oracle_hidden_reserve)
      .def_readwrite("min_points", &RootMateProbeConfig::min_points)
      .def_readwrite("trigger_value", &RootMateProbeConfig::trigger_value)
      .def_readwrite("endgame_points", &RootMateProbeConfig::endgame_points)
      .def_readwrite("max_nodes", &RootMateProbeConfig::max_nodes)
      .def_readwrite("time_limit_ms", &RootMateProbeConfig::time_limit_ms)
      .def_readwrite("endgame_max_nodes", &RootMateProbeConfig::endgame_max_nodes)
      .def_readwrite("endgame_time_limit_ms", &RootMateProbeConfig::endgame_time_limit_ms)
      .def_readwrite("min_depth", &RootMateProbeConfig::min_depth)
      .def_readwrite("max_depth", &RootMateProbeConfig::max_depth)
      .def_readwrite("endgame_exact_depth", &RootMateProbeConfig::endgame_exact_depth)
      .def_readwrite("max_cache_states", &RootMateProbeConfig::max_cache_states)
      .def_readwrite("warm_start_nodes", &RootMateProbeConfig::warm_start_nodes)
      .def_readwrite("warm_start_time_ms", &RootMateProbeConfig::warm_start_time_ms)
      .def_readwrite("memory_budget_bytes", &RootMateProbeConfig::memory_budget_bytes)
      .def_readwrite("jobs", &RootMateProbeConfig::jobs);

  py::class_<RootMateProbeResult>(m, "RootMateProbeResult")
      .def_readonly("attempted", &RootMateProbeResult::attempted)
      .def_readonly("proven", &RootMateProbeResult::proven)
      .def_readonly("value_proven", &RootMateProbeResult::value_proven)
      .def_readonly("depth", &RootMateProbeResult::depth)
      .def_readonly("action_code", &RootMateProbeResult::action_code)
      .def_readonly("action_id", &RootMateProbeResult::action_id)
      .def_readonly("nodes", &RootMateProbeResult::nodes)
      .def_readonly("elapsed_ms", &RootMateProbeResult::elapsed_ms)
      .def_readonly("stop_reason", &RootMateProbeResult::stop_reason)
      .def_readonly("value_triggered", &RootMateProbeResult::value_triggered);

  py::class_<NearMateRootAction>(m, "NearMateRootAction")
      .def_readonly("action_code", &NearMateRootAction::action_code)
      .def_readonly("value", &NearMateRootAction::value)
      .def_readonly("lower", &NearMateRootAction::lower)
      .def_readonly("upper", &NearMateRootAction::upper);
  py::class_<NearMateReveal>(m, "NearMateReveal")
      .def_readonly("card", &NearMateReveal::card)
      .def_readonly("weight", &NearMateReveal::weight)
      .def_readonly("value", &NearMateReveal::value);
  py::class_<csplendor::NearMateDepthBound>(m, "NearMateDepthBound")
      .def_readonly("depth", &csplendor::NearMateDepthBound::depth)
      .def_readonly("lower", &csplendor::NearMateDepthBound::lower)
      .def_readonly("upper", &csplendor::NearMateDepthBound::upper)
      .def_readonly("decided", &csplendor::NearMateDepthBound::decided);
  py::class_<csplendor::NearMateAttempt>(m, "NearMateAttempt")
      .def_readonly("depth", &csplendor::NearMateAttempt::depth)
      .def_readonly("threshold", &csplendor::NearMateAttempt::threshold)
      .def_readonly("verdict", &csplendor::NearMateAttempt::verdict)
      .def_readonly("nodes", &csplendor::NearMateAttempt::nodes)
      .def_readonly("elapsed_ms", &csplendor::NearMateAttempt::elapsed_ms)
      .def_readonly("unknown_reason", &csplendor::NearMateAttempt::unknown_reason);
  py::class_<csplendor::NearMateSearchConfig>(m, "NearMateSearchConfig")
      .def(py::init<>())
      .def_readwrite("attacker", &csplendor::NearMateSearchConfig::attacker)
      .def_readwrite("min_depth", &csplendor::NearMateSearchConfig::min_depth)
      .def_readwrite("max_depth", &csplendor::NearMateSearchConfig::max_depth)
      .def_readwrite("thresholds", &csplendor::NearMateSearchConfig::thresholds)
      .def_readwrite("max_nodes", &csplendor::NearMateSearchConfig::max_nodes)
      .def_readwrite("time_limit_seconds", &csplendor::NearMateSearchConfig::time_limit_seconds)
      .def_readwrite("no_take_probe", &csplendor::NearMateSearchConfig::no_take_probe)
      .def_readwrite("line_transplant", &csplendor::NearMateSearchConfig::line_transplant)
      .def_readwrite("max_memo_states", &csplendor::NearMateSearchConfig::max_memo_states)
      .def_readwrite("memory_budget_bytes", &csplendor::NearMateSearchConfig::memory_budget_bytes);
  py::class_<csplendor::NearMateSearchResult>(m, "NearMateSearchResult")
      .def_readonly("thresholds", &csplendor::NearMateSearchResult::thresholds)
      .def_readonly("lower", &csplendor::NearMateSearchResult::lower)
      .def_readonly("upper", &csplendor::NearMateSearchResult::upper)
      .def_readonly("lower_depth", &csplendor::NearMateSearchResult::lower_depth)
      .def_readonly("upper_depth", &csplendor::NearMateSearchResult::upper_depth)
      .def_readonly("bounds", &csplendor::NearMateSearchResult::bounds)
      .def_readonly("has_best_action", &csplendor::NearMateSearchResult::has_best_action)
      .def_readonly("best_action", &csplendor::NearMateSearchResult::best_action)
      .def_readonly("best_action_id", &csplendor::NearMateSearchResult::best_action_id)
      .def_readonly("root_actions", &csplendor::NearMateSearchResult::root_actions)
      .def_readonly("best_action_reveals", &csplendor::NearMateSearchResult::best_action_reveals)
      .def_readonly("undecided", &csplendor::NearMateSearchResult::undecided)
      .def_readonly("stop_reason", &csplendor::NearMateSearchResult::stop_reason)
      .def_readonly("attempts", &csplendor::NearMateSearchResult::attempts)
      .def_readonly("nodes", &csplendor::NearMateSearchResult::nodes)
      .def_readonly("elapsed_ms", &csplendor::NearMateSearchResult::elapsed_ms);

  py::class_<RevealVerifiedLineEntry>(m, "MateLineEntry")
      .def_readonly("action_code", &RevealVerifiedLineEntry::action_code)
      .def_readonly("reveal_card", &RevealVerifiedLineEntry::reveal_card)
      .def_readonly("action_count", &RevealVerifiedLineEntry::action_count);
  py::class_<csplendor::ExactMateSearchConfig>(m, "ExactMateSearchConfig")
      .def(py::init<>())
      .def_readwrite("attacker", &csplendor::ExactMateSearchConfig::attacker)
      .def_readwrite("min_depth", &csplendor::ExactMateSearchConfig::min_depth)
      .def_readwrite("max_depth", &csplendor::ExactMateSearchConfig::max_depth)
      .def_readwrite("max_nodes", &csplendor::ExactMateSearchConfig::max_nodes)
      .def_readwrite("time_limit_seconds", &csplendor::ExactMateSearchConfig::time_limit_seconds)
      .def_readwrite("max_memo_states", &csplendor::ExactMateSearchConfig::max_memo_states)
      .def_readwrite("memory_budget_bytes", &csplendor::ExactMateSearchConfig::memory_budget_bytes)
      .def_readwrite("jobs", &csplendor::ExactMateSearchConfig::jobs);
  py::class_<csplendor::ExactMateSearchResult>(m, "ExactMateSearchResult")
      .def_readonly("status", &csplendor::ExactMateSearchResult::status)
      .def_readonly("stop_reason", &csplendor::ExactMateSearchResult::stop_reason)
      .def_readonly("mate_depth", &csplendor::ExactMateSearchResult::mate_depth)
      .def_readonly("verified_no_mate_through_depth",
                    &csplendor::ExactMateSearchResult::verified_no_mate_through_depth)
      .def_readonly("line", &csplendor::ExactMateSearchResult::line)
      .def_readonly("has_winning_root_action",
                    &csplendor::ExactMateSearchResult::has_winning_root_action)
      .def_readonly("winning_root_action", &csplendor::ExactMateSearchResult::winning_root_action)
      .def_readonly("winning_root_action_id",
                    &csplendor::ExactMateSearchResult::winning_root_action_id)
      .def_readonly("nodes", &csplendor::ExactMateSearchResult::nodes)
      .def_readonly("elapsed_ms", &csplendor::ExactMateSearchResult::elapsed_ms);
  m.def(
      "exact_mate_search",
      [](const Game &game, const csplendor::ExactMateSearchConfig &config) {
        Game input_snapshot = game.clone_light();
        py::gil_scoped_release release;
        return csplendor::exact_mate_search(input_snapshot, config);
      },
      py::arg("game"), py::arg("config"));

  // csplendor.mate_depth (doc/mate_usage.md「深さ掃引」): the return dicts
  // of search_reveal_verified_mate_depths / _anytime without "format" and
  // with the USI strings left None; the Python wrapper adds both.
  m.def(
      "permanent_no_mate_certificate",
      [](const Game &game, int attacker) {
        if (attacker < 0 || attacker >= Board::NUM_PLAYERS)
          throw std::invalid_argument("attacker must be 0 or 1");
        return certificate_to_py(csplendor::permanent_no_mate_certificate(game, attacker));
      },
      py::arg("game"), py::arg("attacker"));
  m.def(
      "mate_depth_search_cpp",
      [](const Game &game, int attacker, int min_depth, int max_depth, uint64_t max_nodes,
         double time_limit_seconds, std::optional<uint64_t> required_root_action,
         std::vector<uint64_t> preferred_attacker_actions, unsigned jobs,
         std::shared_ptr<csplendor::solver_internal::RevealSearchCancellationToken> cancellation_token,
         bool include_proof_dag, size_t proof_dag_node_limit, size_t proof_dag_edge_limit,
         const std::string &proof_dag_format, const std::optional<MateOrderHintsHandle> &order_hints,
         bool line_transplant, bool no_take_probe, size_t max_memo_states) {
        if (proof_dag_format != "v1" && proof_dag_format != "compact")
          throw std::invalid_argument("proof_dag_format must be 'v1' or 'compact'");
        csplendor::ExactMateSearchConfig config = sweep_config(
            attacker, min_depth, max_depth, max_nodes, time_limit_seconds, required_root_action,
            std::move(preferred_attacker_actions), jobs, std::move(cancellation_token), order_hints,
            line_transplant, no_take_probe, max_memo_states);
        config.include_proof_dag = include_proof_dag;
        config.proof_dag_node_limit = proof_dag_node_limit;
        config.proof_dag_edge_limit = proof_dag_edge_limit;
        const csplendor::ExactMateSearchResult result =
            run_sweep(game, config, &csplendor::exact_mate_search);
        const bool permanent = !result.certificate.kind.empty();

        py::list attempts;
        for (const csplendor::ExactMateAttempt &attempt : result.attempts) {
          const RevealVerifiedSearchResult &search = attempt.search;
          py::dict item;
          item["depth"] = attempt.depth;
          item["status"] = attempt.status;
          item["proven"] = search.proven;
          item["reason"] = search.reason;
          item["unknown_reason"] = none_if_empty(search.unknown_reason);
          item["memoized_states"] = search.memoized_states;
          item["stats"] = search_stats_to_py(search.stats);
          item["line"] = line_to_py(search.line);
          if (search.proven && include_proof_dag)
            item["proof_dag"] = proof_dag_format == "compact"
                                    ? proof_dag_to_py_compact(search.proof_dag)
                                    : proof_dag_to_py_v1(search.proof_dag);
          item["jobs"] = search.jobs;
          attempts.append(item);
        }

        py::dict out;
        out["status"] = result.status;
        out["stop_reason"] = result.stop_reason;
        out["attacker"] = attacker;
        out["min_depth"] = min_depth;
        out["max_depth"] = max_depth;
        out["mate_depth"] = none_if_negative(result.mate_depth);
        out["winning_root_action"] =
            result.has_winning_root_action ? py::cast(result.winning_root_action) : py::none();
        out["winning_root_action_usi"] = py::none();
        out["last_completed_depth"] = none_if_negative(result.last_completed_depth);
        out["verified_no_mate_through_depth"] =
            none_if_negative(result.verified_no_mate_through_depth);
        out["minimal_within_range"] = result.mate_depth >= 0;
        out["permanent_no_mate_proven"] = permanent;
        out["permanent_no_mate_certificate"] = certificate_to_py(result.certificate);
        out["jobs"] = result.jobs;
        out["exact"] = result.exact;
        if (!permanent)
          out["restricted_probe"] = !result.exact;
        out["required_root_action"] =
            required_root_action ? py::cast(*required_root_action) : py::none();
        out["required_root_action_usi"] = py::none();
        out["attempts"] = attempts;
        out["stats"] = sweep_stats_to_py(result);
        return out;
      },
      py::arg("game"), py::arg("attacker"), py::arg("min_depth"), py::arg("max_depth"),
      py::arg("max_nodes"), py::arg("time_limit_seconds"), py::arg("required_root_action"),
      py::arg("preferred_attacker_actions"), py::arg("jobs"), py::arg("cancellation_token"),
      py::arg("include_proof_dag"), py::arg("proof_dag_node_limit"),
      py::arg("proof_dag_edge_limit"), py::arg("proof_dag_format"), py::arg("order_hints"),
      py::arg("line_transplant"), py::arg("no_take_probe"), py::arg("max_memo_states"));
  m.def(
      "mate_anytime_search_cpp",
      [](const Game &game, int attacker, int min_depth, int max_depth, uint64_t max_nodes,
         double time_limit_seconds, std::optional<uint64_t> required_root_action,
         std::vector<uint64_t> preferred_attacker_actions, unsigned jobs,
         std::shared_ptr<csplendor::solver_internal::RevealSearchCancellationToken> cancellation_token,
         const std::optional<MateOrderHintsHandle> &order_hints, bool line_transplant,
         bool no_take_probe, size_t max_memo_states) {
        const csplendor::ExactMateSearchResult result = run_sweep(
            game,
            sweep_config(attacker, min_depth, max_depth, max_nodes, time_limit_seconds,
                         required_root_action, std::move(preferred_attacker_actions), jobs,
                         std::move(cancellation_token), order_hints, line_transplant,
                         no_take_probe, max_memo_states),
            &csplendor::anytime_mate_search);
        py::dict out;
        out["status"] = result.status;
        out["stop_reason"] = result.stop_reason;
        if (!result.certificate.kind.empty()) {
          out["mate_depth"] = py::none();
          out["winning_root_action"] = py::none();
          out["winning_root_action_usi"] = py::none();
          out["minimal_depth_proven"] = false;
          out["permanent_no_mate_proven"] = true;
          out["permanent_no_mate_certificate"] = certificate_to_py(result.certificate);
          out["attempts"] = py::list();
          py::dict stats;
          stats["nodes"] = 0;
          stats["elapsed_ms"] = 0.0;
          out["stats"] = stats;
          return out;
        }

        py::list attempts;
        for (const csplendor::ExactMateAttempt &attempt : result.attempts) {
          const RevealVerifiedSearchResult &search = attempt.search;
          py::dict item;
          item["depth"] = attempt.depth;
          item["status"] = attempt.status;
          item["native_status"] = native_status(search);
          item["reason"] = search.reason;
          item["unknown_reason"] = none_if_empty(search.unknown_reason);
          item["stats"] = search_stats_to_py(search.stats);
          item["line"] = line_to_py(search.line);
          item["jobs"] = search.jobs;
          attempts.append(item);
        }
        out["attacker"] = attacker;
        out["min_depth"] = min_depth;
        out["max_depth"] = max_depth;
        out["mate_depth"] = none_if_negative(result.mate_depth);
        out["winning_root_action"] =
            result.has_winning_root_action ? py::cast(result.winning_root_action) : py::none();
        out["winning_root_action_usi"] = py::none();
        out["minimal_depth_proven"] = false;
        out["verified_no_mate_through_depth"] = py::none();
        out["permanent_no_mate_proven"] = false;
        out["permanent_no_mate_certificate"] = py::none();
        out["jobs"] = result.jobs;
        out["attempts"] = attempts;
        py::dict stats;
        stats["nodes"] = result.nodes;
        stats["elapsed_ms"] = result.elapsed_ms;
        out["stats"] = stats;
        return out;
      },
      py::arg("game"), py::arg("attacker"), py::arg("min_depth"), py::arg("max_depth"),
      py::arg("max_nodes"), py::arg("time_limit_seconds"), py::arg("required_root_action"),
      py::arg("preferred_attacker_actions"), py::arg("jobs"), py::arg("cancellation_token"),
      py::arg("order_hints"), py::arg("line_transplant"), py::arg("no_take_probe"),
      py::arg("max_memo_states"));

  m.def(
      "near_mate_search",
      [](const Game &game, const csplendor::NearMateSearchConfig &config,
         const std::optional<MateOrderHintsHandle> &order_hints,
         const std::shared_ptr<csplendor::solver_internal::RevealSearchCancellationToken>
             &cancellation_token) {
        Game input_snapshot = game.clone_light();
        py::gil_scoped_release release;
        return csplendor::near_mate_search(
            input_snapshot, config,
            order_hints ? order_hints->table : std::shared_ptr<const PositionOrderHints>{},
            cancellation_token);
      },
      py::arg("game"), py::arg("config"), py::arg("order_hints") = py::none(),
      py::arg("cancellation_token") = nullptr);

  m.def(
      "root_mate_probe",
      [](const Game &game, const RootMateProbeConfig &config,
         std::optional<double> previous_value,
         std::optional<double> time_limit_seconds) {
        if (config.min_depth < 1 || config.max_depth < config.min_depth ||
            config.endgame_exact_depth < 0)
          throw std::invalid_argument("depth range must satisfy 1 <= min_depth <= max_depth");
        // A non-finite limit would overflow the integer clock of the probe's deadline.
        if (time_limit_seconds && !(std::isfinite(*time_limit_seconds) && *time_limit_seconds >= 0.0))
          throw std::invalid_argument("time_limit_seconds must be finite and non-negative");
        Game input_snapshot = game.clone_light();
        py::gil_scoped_release release;
        return csplendor::root_mate_probe(input_snapshot, config, previous_value,
                               time_limit_seconds);
      },
      py::arg("game"), py::arg("config") = RootMateProbeConfig{},
      py::arg("previous_value") = py::none(),
      py::arg("time_limit_seconds") = py::none());

  using csplendor::solver_internal::RevealSearchCancellationToken;
  py::class_<RevealSearchCancellationToken,
             std::shared_ptr<RevealSearchCancellationToken>>(
      m, "MateSearchCancellationToken")
      .def(py::init<std::shared_ptr<RevealSearchCancellationToken>>(),
           py::arg("parent") = nullptr)
      .def("request_cancel",
           &RevealSearchCancellationToken::request_cancel)
      .def("reset", &RevealSearchCancellationToken::reset)
      .def_property_readonly("is_cancelled",
                             &RevealSearchCancellationToken::is_cancelled);

  // Opaque move-ordering table built once in Python (numpy arrays) and shared
  // by every solver call of a search, including the parallel root branches.
  py::class_<MateOrderHintsHandle>(m, "MateOrderHints")
      .def(py::init([](py::array_t<uint64_t, py::array::c_style | py::array::forcecast> keys,
                       py::array_t<int64_t, py::array::c_style | py::array::forcecast> offsets,
                       py::array_t<uint64_t, py::array::c_style | py::array::forcecast> codes,
                       int attacker_restrict_top_k) {
             if (keys.ndim() != 1 || offsets.ndim() != 1 || codes.ndim() != 1)
               throw std::invalid_argument("keys, offsets and codes must be 1-D");
             const auto n = static_cast<size_t>(keys.shape(0));
             if (static_cast<size_t>(offsets.shape(0)) != n + 1)
               throw std::invalid_argument("offsets must have len(keys) + 1 entries");
             if (attacker_restrict_top_k < 0)
               throw std::invalid_argument("attacker_restrict_top_k must be non-negative");
             auto table = std::make_shared<PositionOrderHints>();
             table->reserve(n);
             const auto *key = keys.data();
             const auto *offset = offsets.data();
             const auto *code = codes.data();
             const auto total = static_cast<int64_t>(codes.shape(0));
             for (size_t index = 0; index < n; ++index) {
               const int64_t start = offset[index], stop = offset[index + 1];
               if (start < 0 || stop < start || stop > total)
                 throw std::invalid_argument("offsets must be non-decreasing within codes");
               (*table)[key[index]].assign(code + start, code + stop);
             }
             MateOrderHintsHandle handle;
             handle.table = std::move(table);
             handle.attacker_restrict_top_k = attacker_restrict_top_k;
             return handle;
           }),
           py::arg("keys"), py::arg("offsets"), py::arg("codes"),
           py::arg("attacker_restrict_top_k") = 0)
      .def("__len__", [](const MateOrderHintsHandle &h) { return h.table ? h.table->size() : 0; })
      .def_property_readonly("attacker_restrict_top_k",
                             [](const MateOrderHintsHandle &h) { return h.attacker_restrict_top_k; });

  py::class_<RevealVerifiedSolver>(m, "NativeMateSearchSession")
      .def(
          py::init([](int attacker) {
            if (attacker < 0 || attacker >= Board::NUM_PLAYERS)
              throw std::invalid_argument("attacker must be 0 or 1");
            return RevealVerifiedSolver(attacker, 0, 0, 0.0, {}, false, 0, 0,
                                        UINT64_MAX, false, 0, true, true);
          }),
          py::arg("attacker"))
      .def(
          "search",
          [](RevealVerifiedSolver &session, const Game &game, int depth,
             uint64_t max_nodes, double time_limit_seconds,
             const std::vector<uint64_t> &preferred_attacker_actions,
             const std::shared_ptr<RevealSearchCancellationToken>
                 &cancellation_token,
             size_t max_cache_states,
             const std::optional<MateOrderHintsHandle> &order_hints,
             bool line_transplant, bool no_take_probe, size_t max_memo_states) {
            if (depth < 0)
              throw std::invalid_argument("depth must be non-negative");
            Game input_snapshot = game.clone_light();
            RevealVerifiedSearchResult result;
            {
              py::gil_scoped_release release;
              session.set_line_transplant(line_transplant);
              session.set_no_take_probe(no_take_probe);
              session.set_max_memo_states(max_memo_states);
              if (order_hints)
                session.set_order_hints(order_hints->table,
                                        order_hints->attacker_restrict_top_k);
              else
                session.set_order_hints(nullptr, 0);
              result = session.solve_reusing_exact_cache(
                  input_snapshot, depth, max_nodes, time_limit_seconds,
                  preferred_attacker_actions, cancellation_token,
                  max_cache_states);
            }

            py::dict stats;
            stats["nodes"] = result.stats.nodes;
        stats["hint_lookups"] = result.stats.hint_lookups;
        stats["hint_hits"] = result.stats.hint_hits;
        stats["hint_restricted_nodes"] = result.stats.hint_restricted_nodes;
        stats["line_order_hits"] = result.stats.line_order_hits;
        stats["probe_dropped_actions"] = result.stats.probe_dropped_actions;
        stats["memo_flushes"] = result.stats.memo_flushes;
        stats["blank_cut_attempts"] = result.stats.blank_cut_attempts;
        stats["blank_cut_proofs"] = result.stats.blank_cut_proofs;
        stats["last_reply_cut_attempts"] = result.stats.last_reply_cut_attempts;
        stats["last_reply_cut_proofs"] = result.stats.last_reply_cut_proofs;
        stats["reach_cut_refutations"] = result.stats.reach_cut_refutations;
            stats["memo_hits"] = result.stats.memo_hits;
            stats["persistent_memo_hits"] =
                result.stats.persistent_memo_hits;
            stats["iterative_order_hits"] =
                result.stats.iterative_order_hits;
            stats["terminal_nodes"] = result.stats.terminal_nodes;
            stats["legal_moves"] = result.stats.legal_moves;
            stats["reveal_branches"] = result.stats.reveal_branches;
            stats["final_round_reveal_collapses"] =
                result.stats.final_round_reveal_collapses;
            stats["final_round_score_prunes"] =
                result.stats.final_round_score_prunes;
            stats["final_round_direct_resolutions"] =
                result.stats.final_round_direct_resolutions;
            stats["oracle_purchase_actions"] =
                result.stats.oracle_purchase_actions;
            stats["oracle_reserve_actions"] =
                result.stats.oracle_reserve_actions;
            stats["deck_reserve_candidates"] =
                result.stats.deck_reserve_candidates;
            stats["deck_reserve_branches"] =
                result.stats.deck_reserve_branches;
            stats["elapsed_ms"] = result.stats.elapsed_ms;

            py::list line;
            for (const RevealVerifiedLineEntry &entry : result.line) {
              py::dict item;
              item["action_code"] = entry.action_code;
              item["reveal_card"] = entry.reveal_card < 0
                                          ? py::none()
                                          : py::cast(entry.reveal_card);
              item["action_count"] = entry.action_count;
              line.append(item);
            }

            py::dict payload;
            payload["proven"] = result.proven;
            payload["attacker"] = result.attacker;
            payload["depth"] = result.depth;
            payload["reason"] = result.reason;
            payload["unknown_reason"] = result.unknown_reason.empty()
                                            ? py::none()
                                            : py::cast(result.unknown_reason);
            payload["memoized_states"] = result.memoized_states;
            payload["stats"] = stats;
            payload["line"] = line;
            return payload;
          },
          py::arg("game"), py::arg("depth"), py::arg("max_nodes") = 0,
          py::arg("time_limit_seconds") = 0.0,
          py::arg("preferred_attacker_actions") =
              std::vector<uint64_t>{},
          py::arg("cancellation_token") = nullptr,
          py::arg("max_cache_states") = 0,
          py::arg("order_hints") = py::none(),
          py::arg("line_transplant") = true,
          py::arg("no_take_probe") = false,
      py::arg("max_memo_states") = 0)
      .def("clear", &RevealVerifiedSolver::clear_exact_cache)
      .def("trim", &RevealVerifiedSolver::trim_exact_cache,
           py::arg("max_cache_states"))
      .def_property_readonly("memoized_states",
                             &RevealVerifiedSolver::exact_cache_size);

  m.def(
      "solve_visible_only_winner_cpp",
      [](const Game &game, uint64_t max_nodes, double time_limit_seconds,
         size_t max_memo_states) {
        // Snapshot while the GIL still excludes Python-side Board mutation.
        // The solver releases the GIL and must not keep reading the caller's
        // live vectors concurrently with Python editor setters.
        Game input_snapshot = game.clone_light();
        VisibleOnlySearchResult result;
        {
          py::gil_scoped_release release;
          result = VisibleOnlySolver(max_nodes, time_limit_seconds, max_memo_states)
                       .solve(input_snapshot);
        }

        py::dict stats;
        stats["nodes"] = result.stats.nodes;
        stats["memo_hits"] = result.stats.memo_hits;
        stats["terminal_nodes"] = result.stats.terminal_nodes;
        stats["legal_moves"] = result.stats.legal_moves;
        stats["elapsed_ms"] = result.stats.elapsed_ms;

        py::list line;
        for (const VisibleOnlyLineEntry &entry : result.line) {
          py::dict item;
          item["action_code"] = entry.action_code;
          item["winner"] = entry.winner;
          item["reason"] = entry.reason;
          item["action_count"] = entry.action_count;
          line.append(item);
        }

        py::dict payload;
        payload["winner"] = result.winner;
        payload["forced_win_depth"] =
            result.forced_win_depth < 0 ? py::none()
                                        : py::cast(result.forced_win_depth);
        payload["simple_payment_mode"] = result.simple_payment_mode;
        payload["winner_reason"] = result.winner_reason;
        payload["unknown_reason"] =
            result.unknown_reason.empty() ? py::none()
                                          : py::cast(result.unknown_reason);
        payload["memoized_states"] = result.memoized_states;
        payload["stats"] = stats;
        payload["line"] = line;
        return payload;
      },
      py::arg("game"), py::arg("max_nodes") = 0,
      py::arg("time_limit_seconds") = 0.0, py::arg("max_memo_states") = 0);

  m.def(
      "solve_reveal_verified_frontier_cpp",
      [](const Game &game, int attacker, int depth, uint64_t max_nodes,
         double time_limit_seconds, size_t edge_limit,
         const std::vector<uint64_t> &preferred_attacker_actions) {
        if (attacker < 0 || attacker >= Board::NUM_PLAYERS)
          throw std::invalid_argument("attacker must be 0 or 1");
        if (depth < 0)
          throw std::invalid_argument("depth must be non-negative");
        Game input_snapshot = game.clone_light();
        RevealVerifiedFrontierResult result;
        {
          py::gil_scoped_release release;
          result = RevealVerifiedSolver(attacker, depth, max_nodes,
                                        time_limit_seconds,
                                        preferred_attacker_actions)
                       .expand_frontier(input_snapshot, edge_limit);
        }

        py::list edges;
        for (const RevealVerifiedFrontierEdge &edge : result.edges) {
          py::dict item;
          item["action_code"] = edge.action_code;
          item["reveal_card"] =
              edge.reveal_card < 0 ? py::none() : py::cast(edge.reveal_card);
          item["child_depth"] = edge.child_depth;
          item["child_game"] =
              py::cast(edge.child, py::return_value_policy::copy);
          edges.append(item);
        }

        py::dict payload;
        payload["proven"] = result.proven;
        payload["complete"] = result.complete;
        payload["attacker"] = result.attacker;
        payload["depth"] = result.depth;
        payload["player"] = result.player;
        payload["winner"] = result.winner;
        payload["waiting_noble"] = result.waiting_noble;
        payload["waiting_return"] = result.waiting_return;
        payload["kind"] = result.kind;
        payload["resolution"] = result.resolution.empty()
                                    ? py::none()
                                    : py::cast(result.resolution);
        payload["reason"] = result.reason;
        payload["unknown_reason"] = result.unknown_reason.empty()
                                        ? py::none()
                                        : py::cast(result.unknown_reason);
        payload["memoized_states"] = result.memoized_states;
        payload["stats"] = search_stats_to_py(result.stats);
        payload["edges"] = edges;
        return payload;
      },
      py::arg("game"), py::arg("attacker"), py::arg("depth"),
      py::arg("max_nodes") = 0, py::arg("time_limit_seconds") = 0.0,
      py::arg("edge_limit") = 250000,
      py::arg("preferred_attacker_actions") = std::vector<uint64_t>{});

  m.def(
      "near_mate_probability_cpp",
      [](const Game &game, int attacker, int depth, uint64_t max_nodes,
         double time_limit_seconds, bool root_exact, bool no_take_probe,
         bool line_transplant, size_t max_memo_states,
         const std::optional<MateOrderHintsHandle> &order_hints,
         const std::shared_ptr<RevealSearchCancellationToken>
             &cancellation_token, double alpha, double beta,
         uint64_t required_root_action) {
        if (attacker < 0 || attacker >= Board::NUM_PLAYERS)
          throw std::invalid_argument("attacker must be 0 or 1");
        if (depth < 0)
          throw std::invalid_argument("depth must be non-negative");
        Game input_snapshot = game.clone_light();
        NearMateResult result;
        {
          py::gil_scoped_release release;
          RevealVerifiedSolver solver(attacker, depth, max_nodes,
                                      time_limit_seconds, {}, false, 0, 0,
                                      UINT64_MAX, false, 0, true, true,
                                      cancellation_token);
          solver.set_line_transplant(line_transplant);
          solver.set_no_take_probe(no_take_probe);
          solver.set_max_memo_states(max_memo_states);
          if (order_hints)
            solver.set_order_hints(order_hints->table, 0);
          result = solver.near_mate(input_snapshot, root_exact, alpha, beta,
                                    required_root_action);
        }
        py::dict stats;
        stats["nodes"] = result.stats.nodes;
        stats["memo_hits"] = result.stats.memo_hits;
        stats["terminal_nodes"] = result.stats.terminal_nodes;
        stats["legal_moves"] = result.stats.legal_moves;
        stats["line_order_hits"] = result.stats.line_order_hits;
        stats["probe_dropped_actions"] = result.stats.probe_dropped_actions;
        stats["memo_flushes"] = result.stats.memo_flushes;
        stats["blank_cut_attempts"] = result.stats.blank_cut_attempts;
        stats["blank_cut_proofs"] = result.stats.blank_cut_proofs;
        stats["last_reply_cut_attempts"] = result.stats.last_reply_cut_attempts;
        stats["last_reply_cut_proofs"] = result.stats.last_reply_cut_proofs;
        stats["reach_cut_refutations"] = result.stats.reach_cut_refutations;
        stats["hint_hits"] = result.stats.hint_hits;
        stats["elapsed_ms"] = result.stats.elapsed_ms;
        py::list root_actions;
        for (const NearMateRootAction &entry : result.root_actions) {
          py::dict item;
          item["action_code"] = entry.action_code;
          item["value"] = entry.value;
          item["lower"] = entry.lower;
          item["upper"] = entry.upper;
          root_actions.append(item);
        }
        py::list reveals;
        for (const NearMateReveal &entry : result.best_action_reveals) {
          py::dict item;
          item["card"] = entry.card < 0 ? py::none() : py::cast(entry.card);
          item["weight"] = entry.weight;
          item["value"] = entry.value;
          reveals.append(item);
        }
        py::dict payload;
        payload["complete"] = result.complete;
        payload["attacker"] = result.attacker;
        payload["depth"] = result.depth;
        payload["value"] = result.value;
        payload["best_action"] =
            result.has_best_action ? py::cast(result.best_action) : py::none();
        payload["root_actions"] = root_actions;
        payload["best_action_reveals"] = reveals;
        payload["unknown_reason"] = result.unknown_reason.empty()
                                        ? py::none()
                                        : py::cast(result.unknown_reason);
        payload["memoized_states"] = result.memoized_states;
        payload["stats"] = stats;
        return payload;
      },
      py::arg("game"), py::arg("attacker"), py::arg("depth"),
      py::arg("max_nodes") = 0, py::arg("time_limit_seconds") = 0.0,
      py::arg("root_exact") = true, py::arg("no_take_probe") = false,
      py::arg("line_transplant") = true, py::arg("max_memo_states") = 0,
      py::arg("order_hints") = py::none(),
      py::arg("cancellation_token") = nullptr,
      py::arg("alpha") = 0.0, py::arg("beta") = 1.0,
      py::arg("required_root_action") = UINT64_MAX);

  m.def(
      "solve_reveal_verified_mate_cpp",
      [](const Game &game, int attacker, int depth, uint64_t max_nodes,
         double time_limit_seconds,
         const std::vector<uint64_t> &preferred_attacker_actions,
         bool include_proof_dag, size_t proof_dag_node_limit,
         size_t proof_dag_edge_limit, uint64_t required_root_action,
         bool strict_preferred_attacker_actions,
         size_t strict_preferred_attacker_prefix,
         const std::string &proof_dag_format,
         bool exhaustive_attacker_actions, bool exact_reveal_search,
         const std::shared_ptr<RevealSearchCancellationToken>
             &cancellation_token,
         const std::optional<MateOrderHintsHandle> &order_hints,
         bool line_transplant, bool no_take_probe, size_t max_memo_states,
         unsigned jobs) {
        if (proof_dag_format != "v1" && proof_dag_format != "compact") {
          throw std::invalid_argument(
              "proof_dag_format must be 'v1' or 'compact'");
        }
        if (no_take_probe && exhaustive_attacker_actions) {
          throw std::invalid_argument(
              "no_take_probe requires exhaustive_attacker_actions=False");
        }
        if (order_hints && order_hints->attacker_restrict_top_k > 0 &&
            exhaustive_attacker_actions) {
          // A restricted attacker set cannot refute conclusively; callers of
          // the exhaustive mode must not silently lose that guarantee.
          throw std::invalid_argument(
              "attacker_restrict_top_k requires exhaustive_attacker_actions=False");
        }
        // As above, detach all solver input before releasing the GIL.  The
        // reveal solver reads deck and provenance vectors during its initial
        // clone, so cloning only after release permits a Python data race.
        Game input_snapshot = game.clone_light();
        RevealVerifiedSearchResult result;
        {
          py::gil_scoped_release release;
          RevealVerifiedSolver solver(attacker, depth, max_nodes,
                                      time_limit_seconds,
                                      preferred_attacker_actions,
                                      include_proof_dag,
                                      proof_dag_node_limit,
                                      proof_dag_edge_limit,
                                      required_root_action,
                                      strict_preferred_attacker_actions,
                                      strict_preferred_attacker_prefix,
                                      exhaustive_attacker_actions,
                                      exact_reveal_search,
                                      cancellation_token);
          solver.set_line_transplant(line_transplant);
          solver.set_no_take_probe(no_take_probe);
          solver.set_max_memo_states(max_memo_states);
          solver.set_jobs(jobs);
          if (order_hints)
            solver.set_order_hints(order_hints->table,
                                   order_hints->attacker_restrict_top_k);
          result = solver.solve(input_snapshot);
        }

        py::dict payload;
        payload["proven"] = result.proven;
        payload["attacker"] = result.attacker;
        payload["depth"] = result.depth;
        payload["reason"] = result.reason;
        payload["unknown_reason"] = none_if_empty(result.unknown_reason);
        payload["memoized_states"] = result.memoized_states;
        payload["jobs"] = result.jobs;
        payload["stats"] = search_stats_to_py(result.stats);
        payload["line"] = line_to_py(result.line);
        payload["proof_dag"] =
            proof_dag_format == "compact"
                ? proof_dag_to_py_compact(result.proof_dag)
                : proof_dag_to_py_v1(result.proof_dag);
        return payload;
      },
      py::arg("game"), py::arg("attacker"), py::arg("depth"),
      py::arg("max_nodes") = 0, py::arg("time_limit_seconds") = 0.0,
      py::arg("preferred_attacker_actions") = std::vector<uint64_t>{},
      py::arg("include_proof_dag") = false,
      py::arg("proof_dag_node_limit") = 100000,
      py::arg("proof_dag_edge_limit") = 500000,
      py::arg("required_root_action") = UINT64_MAX,
      py::arg("strict_preferred_attacker_actions") = false,
      py::arg("strict_preferred_attacker_prefix") = 0,
      py::arg("proof_dag_format") = "v1",
      py::arg("exhaustive_attacker_actions") = false,
      py::arg("exact_reveal_search") = false,
      py::arg("cancellation_token") = nullptr,
      py::arg("order_hints") = py::none(),
      py::arg("line_transplant") = true,
      py::arg("no_take_probe") = false,
      py::arg("max_memo_states") = 0,
      py::arg("jobs") = 1);
}

} // namespace csplendor::python
