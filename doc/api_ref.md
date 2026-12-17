# Python API Reference

The `csplendor` package provides a high-level Python interface to the C++ core engine.

## `csplendor.Game`
The main class for controlling game state.

### Constructor
- `Game(seed: int = 0, noble_pool: int = 12)`: Initializes a new game state with an optional random seed.
  `noble_pool=10` never deals nobles 5 (White 4, Red 4) and 11 (Blue 3, Green 3, Black 3), for comparison with
  engines that have only the other ten. Cards are dealt exactly as with 12, and so are the nobles when the 12-noble
  deal of that seed contains neither. Other values raise `ValueError`. The pool only affects the deal and is not
  stored in the game or its snapshots, so recreating a game from its seed needs the same `noble_pool`.

### Properties
- `board`: Returns the `Board` object.
- `simple_payment_mode`: `False` (Game default) enumerates all valid payments;
  `True` selects the minimum-gold payment per purchase. The HTTP creation API
  defaults to `True`, so set the mode explicitly when integrating clients.
- `blank_refill_mode`: Analysis-only blank refill; leave `False` for normal play.
- `legal_actions`: Returns a list of all currently legal `Action` objects.
- `legal_action_codes`: Compact `Action.pack()` values in legal-action order.
- `legal_action_count`: Number of legal actions without constructing Python Actions.
- `requires_forced_pass`: True only when the sole legal action is `PASS`.
- `base_actions`: Returns a filtered list of "base" actions (ignoring return/noble combinations).
- `scores`: Returns a tuple of scores `(player0_score, player1_score)`.
- `turn`: The current turn count.
- `current_player`: The index of the current player (0 or 1).
- `winner`: The winner's index, or -1 if the game is ongoing, -2 for a draw.

### Methods
- `apply(action: Action) -> bool`: Applies an action to the current state.
- `apply_action_code(code: int, record_history: bool = True) -> bool`: Validates
  and applies a packed action. Policy IDs and legal-list indices are not codes.
- `apply_forced_pass(record_history: bool = True) -> bool`: Applies the forced
  pass when no ordinary action exists. If the opponent also cannot act, the
  game ends as a draw.
- `undo() -> bool`: Reverts the last action.
- `is_legal(action: Action) -> bool`: Checks if an action is legal.
- `is_game_over() -> bool`: Returns True if the game has ended.
- `serialize_snapshot() -> bytes`: Serializes the current board, hidden state,
  deck order, and phase without undo history.
- `Game.deserialize_snapshot(snapshot: bytes) -> Game`: Restores a versioned
  lightweight snapshot after validating its rules fingerprint and checksum.
  The current format/rules version is 5; older versions (1-4) are rejected
  and no conversion is provided.
- `Game.snapshot_format_version() -> int`: Returns the binary layout version.
- `Game.snapshot_rules_version() -> int`: Returns the rule-transition version.
- `serialize_information_state(observer: int) -> bytes`: Returns a versioned,
  observer-safe canonical identity for persistent analysis storage. It omits
  deck order and the opponent's hidden reservation IDs and cannot be restored
  as an authoritative `Game`.
- `information_state_hash(observer: int) -> int`: Returns a stable 64-bit
  index for the serialized information state. Persistent stores must compare
  the bytes as well rather than treating the hash as collision-free identity.
- `Game.information_state_format_version() -> int`: Returns the information
  identity layout version.
- `Game.information_state_rules_version() -> int`: Returns its rule-semantic
  version.

Snapshots contain authoritative hidden information. An imperfect-information
search must determinize the restored game for its root observer before use.
See [Versioned Game Snapshot](game_snapshot.md).
See [Versioned information-state identity](information_state.md) for opening
analysis and book keys.

### Board decision phases
- `Board.waiting_noble`: True while the player to move must choose a noble
  (`VISIT_NOBLE` only). Kept for compatibility with `pending_decision`.
- `Board.waiting_return`: True while the player to move must return one token
  after a reservation (visible or deck) that left them with 11 tokens (`RETURN_GEM` only;
  the player keeps the turn and may hold 11 tokens until the return).
- `Board.pending_decision` (read-only int): `0` none, `1` return a token
  (`waiting_return`), `2` choose a noble (`waiting_noble`). Both flags are never
  set at once (state invariant `invalid_pending_decision`).

### Repetition draw and end reason
- A complete position occurring for the fourth time (not necessarily in a
  row) draws the game inside `apply`/`apply_trusted` (doc/engine_specs.md,
  千日手). `Board.REPETITION_DRAW_COUNT` is 4.
- `Board.repetition_keys` (list of int, editable): `repetition_position_key()`
  of the positions since the last card/noble change, start of the final
  round or change of a player's token total, oldest first, ending with the
  current position; empty when that stretch starts at the current position.
  Setting it validates the window (it must end with the current position and
  share its token totals); every other editor change clears it, so set it
  last. Part of the exact and observable hashes (as a multiset), snapshots and
  information states; not a search feature.
- `Board.repetition_count` (read-only int): occurrences of the current
  position in that window (at least 1).
- `Board.repetition_position_key()` (int): exact identity of a position within
  the window (both players' token counts, player to move, pending decisions).
- `Board.end_reason` (`csplendor.GameEndReason`): `NONE` while the game runs,
  `NORMAL` (final round), `STALEMATE` (neither player can act), `REPETITION`.
  State invariant `invalid_repetition_state` rejects inconsistent values.

Seed 0 is deterministic, like any other seed. The current implementation uses
the low 32 bits to seed `mt19937`. Store the engine revision alongside seeds.
`Board.players` and `get_player()` return copies; editor changes must be written
back with `board.set_player(index, player)`. Prefer `Game.apply()` for game play.
Trusted apply methods bypass legality checks and must not receive network input.

### Public card probability API

- `Board.observable_card_pool(observer, level) -> list[int]`: Returns the
  observer-safe union of the physical deck and the opponent's hidden
  reservations for one tier.
- `StateEncoder.encode_public_card_statistics(game, player, observer) ->
  list[float]`: Calculates native posterior summaries including the next-one
  and next-three reveal reachability probabilities.
- `StateEncoder.public_card_feature_size() -> int`: Returns the fixed feature
  length.

The observer argument is mandatory; no full-information physical-deck list is
exposed by this API. The observable pool is invariant under
observer-perspective determinization, and the hidden reservation identity is
never exposed separately.

---

## `csplendor.Action`
Represents a game move.

### Attributes
- `type`: `csplendor.ActionType` (for example `TAKE_DIFFERENT` or `PASS`).
  `RETURN_GEM` (value 7) returns exactly one token during the return phase.
- `take`: List[6] of gems to take (index 0-5).
- `card_id`: ID of the card being purchased or reserved.
- `deck_level`: Level of the deck being reserved (0-2).
- `from_reserved`: Boolean, True if purchasing from hand.
- `gold_as`: List[5] of colors that Gold gems are acting as.
- `return_gems`: List[6] of gems to return if over the limit of 10. Take
  actions carry their returns inline; a reservation (visible or deck) never
  does (the return is a following `RETURN_GEM` action, chosen after the refill
  or the drawn card is seen). For
  `RETURN_GEM` exactly one entry is 1.
  `pack()` encodes the returned colour and `repr(action)` is
  `"RETURN_GEM: c"` (the C++ `Action::returned_color()` helper is not bound to
  Python; read the colour from `return_gems`).
- `noble_choice`: ID of the noble chosen (if multiple eligible).

---

## Static Data Access
- `csplendor.get_card(id: int) -> Card`: Returns the static data for a card.
- `csplendor.get_noble(id: int) -> Noble`: Returns the static data for a noble.
- `csplendor.expand_mate_frontier(game, *, attacker, depth, ...) -> dict`: Verifies and returns only the immediate proof responses for lazy mate replay.
- `csplendor.load_mate_frontier_game(position=..., state=...) -> Game`: Restores a root SPN or an exact lazy-proof child state. Prefer `state` for child nodes because it retains final-round and noble-choice phases.
- `csplendor.solve_reveal_verified_mate_cpp(game, *, attacker, depth, ..., algorithm="dfs", dfpn_table_bytes=0) -> dict`: One depth-limited reveal-verified mate search (`proven`, `line`, `proof_dag`, `stats`). `algorithm="dfpn"` searches the same AND/OR graph with df-pn ([design](mate_dfpn_cpp_design.md)): the same verdicts and mate proof DAGs, and lines with the same meaning (the proving and refuting moves follow the search order, so they may differ from `"dfs"`). The undecided df-pn values live in a fixed-capacity table of at most `dfpn_table_bytes` bytes, growth included (reported as `stats["dfpn_table_bytes"]`, with `dfpn_expansions`, `dfpn_table_stores` and `dfpn_table_replacements`; all zero for `"dfs"`). The default 0 is automatic: a quarter of the memory budget, and `max_memo_states=0` takes the remaining three quarters (`resolve_search_table_caps`). Any other `algorithm` raises `ValueError`. `jobs` (default 1) is the number of threads of a depth-first search of depth 3 or more ([parallel mate search](mate_usage.md)); `jobs=1` is the serial search bit for bit, `jobs=0` is `default_mate_jobs()`. A parallel search returns the same verdict over one shared table; its node counts, statistics, `memoized_states` and line may differ from the serial search. The payload's `jobs` is the number of threads the search ran on (1 for depths 1-2, df-pn, or builds without threads).
- `csplendor.search_reveal_verified_mate_depths(game, *, attacker, min_depth, max_depth, ..., algorithm="dfs", dfpn_table_bytes=0) -> dict`: Safely tests consecutive reveal-verified depths. A conclusive bounded refutation advances to `N + 1`; mate, `Unknown`, cumulative budget exhaustion, or `max_depth` stops the sweep. It never extrapolates bounded no-mate, but can return `permanent_no_mate` with a terminal or score-ceiling certificate. `algorithm` and `dfpn_table_bytes` apply to the native search of every depth; both table caps are resolved once per call from the memory budget (one shared table, never split by `jobs`). `jobs` (default 1; 0 = `default_mate_jobs()`) is passed to the native search of every depth (`attempts[i]["jobs"]` is the threads it ran on); the verdicts do not depend on it. `search_reveal_verified_mate_anytime` and `MateSearchSession` always use `"dfs"`.
- `csplendor.search_reveal_verified_mate_anytime(game, *, attacker, min_depth, max_depth, jobs=..., ...) -> dict`: Deadline-oriented positive-proof search. It may advance after an inconclusive depth and therefore never reports bounded no-mate or minimality.
- `csplendor.MateSearchSession(attacker, *, jobs=..., max_cache_states=2_000_000)`: Reusable AI-facing search session with cooperative cancellation and a bounded exact transposition table retained across depths and turns. It reuses exact descendant results and shallower-depth move ordering. Use `search_anytime()` for live play, `search()` for minimal-depth analysis, and `clear()` between games. `jobs` (default 1; 0 = `default_mate_jobs()`) is the threads of the native searches after the one-thread warm start.
- `max_memo_states` of every mate, near-mate and visible-only search: the transposition-table cap (flushed and refilled at the cap). The default 0 is automatic: at the start of the search the cap is derived once from the free memory ([mate_usage.md「探索のメモリ予算」](mate_usage.md)); a positive value is used as given. `RootMateProbeConfig`, `NearMateSearchConfig` and `ExactMateSearchConfig` also take `memory_budget_bytes` (0 = detect; the WASM caller passes a budget derived from `navigator.deviceMemory`). `RootMateProbeConfig.jobs` and `ExactMateSearchConfig.jobs` (default 1; 0 = `default_mate_jobs()`) are the threads of their fresh depth-first searches (the probe's session warm start and the near-mate search stay on one thread).
- `csplendor.available_memory_bytes() -> int`: Free memory the process may use (Linux `MemAvailable` and cgroup v2 headroom, macOS `host_statistics64`, Windows `GlobalMemoryStatusEx`); 0 when unknown.
- `csplendor.physical_core_count() -> int`: Physical cores this process may run on (SMT siblings counted once; performance cores on Apple silicon), 0 when unknown.
- `csplendor.default_mate_jobs() -> int`: Threads of a parallel mate search for `jobs=0`: `CSPLENDOR_MATE_JOBS` when set to a positive number, otherwise clamp(physical cores - 2, 1, 8) (all performance cores, at most 8, on macOS); 1 without threads (WASM).
- `csplendor.solver_memory_budget_bytes(available_bytes=None) -> int`: Search memory budget: a quarter of `available_bytes` (detected when `None`) clamped to 64 MiB..2 GiB; 512,000,000 bytes when the free memory is unknown (0). A parallel search shares one set of tables, so the budget is not split across threads.
- `csplendor.resolve_max_memo_states(max_memo_states=0, memory_budget_bytes=0) -> int`: The cap a search uses: a positive `max_memo_states` as is, otherwise the budget (`memory_budget_bytes`, or `solver_memory_budget_bytes()` when 0) divided by 256 bytes per state.
- `csplendor.resolve_search_table_caps(max_memo_states=0, dfpn_table_bytes=0, algorithm="dfs", memory_budget_bytes=0) -> tuple[int, int]`: The `(max_memo_states, dfpn_table_bytes)` a search uses. Positive values are kept; for `"dfpn"` a zero `dfpn_table_bytes` is a quarter of the budget and a zero `max_memo_states` is the remaining three quarters divided by 256 bytes per state; for `"dfs"` the df-pn bytes are 0 and the cap equals `resolve_max_memo_states`.
- `csplendor.MateSearchCancellationToken`: Cooperative cancellation token accepted by the stateless mate-search APIs.

## V5 action encoder helpers

`ActionEncoderV5` (3049 ids) is the full-action policy space. Reservations
(visible: 12 ids, deck: 3 ids) carry no return; the return is a 6-slot
`RETURN_GEM` section. See [Action space V5](action_space_v5.md). The former
`ActionEncoderV4` (3121 ids) was removed without migration helpers.

- `ActionEncoderV5.get_action_mask(game) -> numpy.ndarray`: 3049-slot legality mask.
- `ActionEncoderV5.encode` / `decode` / `decode_and_match`: Convert single actions.
- `ActionEncoderV5.legal_action_ids(game) -> numpy.ndarray`: V5 ids of
  `game.legal_actions` in order, as an `int32` array.
- `ActionEncoderV5.schema_version()` / `schema_fingerprint()` / `schema_sections()`.

## V3 action encoder helpers

V3 cannot represent `RETURN_GEM`: during the return phase its mask is empty and
`encode` returns `-1`. Its reservation ids with a return are never legal.

- `ActionEncoderV3.get_action_mask(game) -> numpy.ndarray`: 3133-slot legality mask.
- `ActionEncoderV3.encode(action, game) -> int` / `decode(action_id, game) -> Action` /
  `decode_and_match(action_id, game) -> Action`: Convert single actions.
- `ActionEncoderV3.legal_action_ids(game) -> numpy.ndarray`: The V3 ids of
  `game.legal_actions`, in the same order, as an owning `int32` array. Equal to
  `[ActionEncoderV3.encode(a, game) for a in game.legal_actions]` (including the
  forced `PASS` id 3132 and `-1` for an action the encoder cannot represent), but
  produced by one native enumeration without creating Python `Action` objects.

## Native V3 search (`V3SearchSession`, experimental)

`V3SearchConfig` fields are documented in [V3 multi-game search](mcts_v3.md).
The session works on V5 action ids. `V3SearchConfig.pending_decision_features`
(default `True`) appends two pending-decision features after the seat feature:
`waiting_return` then `waiting_noble` (1.0 when set), so the default `state_dim`
is 316 (314 + 2); set it to `False` to omit them.
`csplendor.v5_semantic_group_id(v5_id)` gives the 139 decision groups used by
the session; `v3_semantic_group_id` keeps its V3 meaning.
`V3SearchConfig.num_threads` (default `1`, must be positive) runs `collect()` and
`apply()` with one worker per game. Rows are concatenated in slot order, so the
collected batches, RNG streams and trees are identical for every thread count.
Both calls release the GIL.
`extend_budget(slot, num_simulations)` raises a slot's total simulation budget
and continues the same tree. A total below the current budget raises
`ValueError`; leaves awaiting `apply()` in that slot, or rollouts already
started, raise `RuntimeError`. `set_root_visit_floor()` totals are checked
against the remaining budget.

## State feature arrays

- `StateEncoder.encode_snapshots(data, offsets, players, public_card_features=True, physical_seat_feature=True,
  pending_decision_features=True) -> numpy.ndarray`: Encodes row i, the snapshot `data[offsets[i]:offsets[i+1]]`
  (`uint8`, `offsets` `int64` of length N+1, `players` `int8` of length N), from the side `players[i]`
  (player and observer alike), in the layout of the `V3SearchSession` leaves. Returns `float32` `(N, dim)`
  and releases the GIL. Raises `ValueError` for an unsupported flag combination, bad offsets or players, or
  a snapshot that `Game.deserialize_snapshot` would reject.

- `StateEncoder.encode(game, observer=-1) -> list[float]`: The existing list API is unchanged.
- `StateEncoder.encode_numpy(game, observer=-1) -> numpy.ndarray`: Returns an independent,
  owning, writable, C-contiguous `float32` array of shape `(196,)`.
- `StateFeaturizer.featurize(game, observer=-1) -> numpy.ndarray`: Uses `encode_numpy`
  directly, without an intermediate Python list.

The feature schema, numerical operations, and observer rules are identical to `encode`.
Use observer 0 or 1 to hide the opponent's private reservation identities; -1 requests full information.
Changing a returned array never changes the game or another result. Retained arrays remain valid
after subsequent calls, game mutation/destruction, and MCTS searches. The GIL stays held.
No caller-owned output buffer is accepted, so there is no partial-write or capacity contract to manage.
Existing invalid-argument/card exceptions remain; an unsuccessful call does not modify earlier arrays.
