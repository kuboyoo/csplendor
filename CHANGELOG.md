# 変更履歴 / Changelog

## 未出荷：深さ掃引を C++ に寄せる（2026-12-19、第3次計画の段 3）

返り値の辞書と拒む引数は変えない。`search_reveal_verified_mate_depths` と `search_reveal_verified_mate_anytime` の
返り値の辞書を、動かす前に ae88d07 で記録し（`tests/test_mate_depth_golden.py`、キーの順と拒む引数の型・文言まで）、
動かした後も同じ。`tests/test_engine_golden.py` も同じ。変わる点は下の最後の項。移行の手段は用意しない。

- 深さのループと永続の不詰みの証明を C++ の `src/exact_mate_search.h` に寄せた。これまで C++ の `exact_mate_search`
  （WASM と `root_mate_probe` 用）は Python の深さ掃引の写しだった。`exact_mate_search` を Python 版の全機能
  （`required_root_action`・優先手・証明 DAG・順序表・制限つきの探り・`line_transplant`・キャンセル・各深さの記録）に
  広げ、anytime の掃引を `anytime_mate_search` として足した。証明は `permanent_no_mate_certificate` の 1 つにし、
  `MateSearchSession.search` もこれを使う。`ExactMateSearchConfig` / `ExactMateSearchResult` の既存のメンバーは変えない
  （splendorgui の `bindings_lab.cpp` が読む）。
- `csplendor/mate_depth.py` は引数の検査と、`format` と USI の文字列の追加だけになった（523 行 → 175 行）。返り値の辞書は
  binding の `mate_depth_search_cpp` / `mate_anytime_search_cpp` が作る。1 回の探索の統計の辞書は、
  `solve_reveal_verified_mate_cpp`・`solve_reveal_verified_frontier_cpp` と共通の関数で作る（キーは同じ）。
- native test `mate_depth_sweep_unit` を足した（乱数の終盤で、反証の連続・詰みの最短・主手順の初手の再証明・スレッド数で
  判定が変わらないこと・anytime が反証を主張しないこと・予算・キャンセル・制限つきの探り・証明。sanitizer でも走る）。
- `tests/test_solver_memory_budget.py` の深さ掃引の 2 件は Python の関数を差し替えて表の上限の渡し方を見ていた。
  上限は C++ で 1 回だけ決めるので、明示した上限・自動の上限での flush の有無で確かめる形に書き直した。
- 速さ（2026-12-19、ae88d07 との交互 7 回の中央値）: 小さな掃引 1,160 回（終盤 29 局面の深さ 1〜3、両関数）は
  0.219 → 0.145 秒（Python のループと辞書の分）。BENCH の深さ 1〜4（root の順序表つき。dlsplendor の mate_hints と同じ
  使い方）は `jobs=1` で 1.473 → 1.424 秒、`jobs=4` で 0.458 → 0.464 秒（並列のゆらぎの内）。`root_mate_probe` 1,044 回は
  0.155 → 0.152 秒。命令数（`scripts/perf_instructions.py`）は 0.997〜1.000 倍。
- `root_mate_probe` の結果は 348 局面（3 周）で ae88d07 と同一（ノード上限だけ、`endgame_exact_depth = 3`）。
- 第三者チェック（Astra・Neon）の指摘で直したもの:
  - `required_root_action` の検査を Python に戻した。`2**64 - 1` が C++ の「指定なし」と同じ値になって検査をすり抜け、
    指定なしで探していた。負の値と `2**64` 以上は pybind11 の変換で `TypeError` になっていた。前と同じく `ValueError`。
  - 厳密な掃引の `time_limit_seconds = NaN` が上限なしになっていた。前と同じく最初の深さの前に
    `unknown`（`cumulative time limit exceeded`）で止まる。anytime の NaN は前と同じく上限なし。
  - 深さの計算を 64 ビットにした。`max_depth = 2**31 - 1` で `int` があふれていた（未定義動作）。
  - golden の 1 ns の 2 件は、時計の刻みの粗い端末（Windows の 100 ns など）で経過が 0 と読めて最初の深さに入りうる
    ので、golden から外して形だけを確かめるテストにした。最初の深さの前に時間で止まる道は NaN で決定的に確かめる。
    境界の値（`required_root_action` の -1・2^64−1・2^64、時間の +inf・NaN、深さ 2^31−1）を golden に足し、
    jobs=2 の深い件でもキーの順・`jobs`・初手の合法性・ノード数の和を確かめる。
  - anytime の C++ の結果の `exact` を、永続の不詰みのときも false にした。`<cstddef>` を足した。
  - 表の上限を深さごとに解き直す退行を捕まえるテスト（`memory_budget_bytes` と明示の上限でノード数が同じ）を足した。
- 変わる点（返り値の辞書と拒む引数は同じ）:
  - 時間の累計に、深さごとの Python の処理（辞書の生成・統計の和・次の呼び出し）が入らなくなった。同じ上限でも、
    届く深さや止まる理由が前と違いうる。
  - GIL は深さごとではなく掃引の全体で 1 回だけ外す。別のスレッドからのキャンセルは前と同じく効く。
  - C++ の `exact_mate_search` を直接呼ぶとき、表の上限の解決を時計の開始の前にした（`elapsed_ms` に入らない）。
    NaN の時間上限は上限なしから「最初の深さの前に止まる」になった（Python 版に合わせた）。
  - `min_depth`・`max_depth` が 2^31−1 を超えると呼び出しの時点で `TypeError`（前はその深さに来たときだけ）。
  - `max_nodes` が 2^64 以上だと、永続の不詰みの局面でも呼び出しの時点で `TypeError`（前は `permanent_no_mate` を返した）。
- `root_mate_probe` の `time_limit_seconds` に NaN・無限大を渡すと `ValueError` にした（前は締め切りの計算が未定義動作）。

## 未出荷：最適化スイッチを消し、V3 の混ぜ直しを OS によらなくする（2026-12-19、第3次計画の段 2）

挙動を変えるのは V3 の混ぜ直しだけ（下の最後の項）。ほかは `tests/test_engine_golden.py` のビット一致層が同じ。
移行の手段は用意しない。

- 最適化スイッチを消し、ON の側だけを残した。CMake の `CSPLENDOR_GROUP_TAKE_CANDIDATES`・`RETURN_RANK_SELECTION`・
  `INCREMENTAL_EXACT_HASH`・`NOBLE_ELIGIBILITY_TABLE`・`SINGLE_PASS_LEGAL_CODES`・`CLOSED_FORM_RETURN_COUNT`・
  `RETURN_PATTERN_TABLE`・`PACKED_CODE_SINK`・`SOLVER_PATH_STACK`・`CARD_EQUIVALENCE_CLASSES`・`COMPACT_FORCED_ACTIONS`・
  `COMPACT_SOLVER_REASONS`・`INCREMENTAL_REVEAL_SEARCH_STATE`・`COMPACT_SOLVER_TT_ENTRIES`・`CACHE_REVEAL_SCORES`・
  `REUSE_SEARCH_SCRATCH`・`SOLVER_NORMAL_ROLLBACK` と、OFF の側のコード、実行時のフラグ（`*_enabled`）、
  benchmark の manifest の比較軸とそのテストを消した。
- 診断用のビルドを消した。`CSPLENDOR_PERF_INSTRUMENTATION`（`src/perf_counters.*`・`perf_counters_unit`・benchmark の
  カウンタと確保回数の計測）と、`CSPLENDOR_VERIFY_INCREMENTAL_HASH`・`VERIFY_REVEAL_SEARCH_STATE`・
  `VERIFY_SOLVER_ROLLBACK`（`solver_rollback_faults.h`）・`VERIFY_REVEAL_SCORE_ORDER`。CI・テストのどれも有効にして
  いなかった。`CSPLENDOR_VERIFY_DELTA_UNDO` はテストが使うので残す。
- splendorgui の WASM は `-D` なしでビルドするので、これまで OFF の側で動いていた。消す前に、サイトと同じフラグの WASM を
  `-D` なしと既定 ON の `-D` 付きで作り、合法手・状態・V3 探索・詰み探索・root の詰みの探りの 693 件を突き合わせ、
  すべて一致した（`doc/refactoring_plan_v3.md` 段 2）。
- 命令数（`scripts/perf_instructions.py`、29e99fa との比較）は 0.985〜0.999 倍。
- 挙動の変更: V3 探索の `opponent_redeterminization` が山札を混ぜ直す方法を、`std::shuffle` から `portable_rng.h` の
  `portable_shuffle` に替えた（種は混ぜ直しのたびに探索の乱数から 1 つ引く）。`std::shuffle` は標準ライブラリごとに
  混ぜ方が違い、同じ種でも Linux・macOS・Windows・サイトの WASM で探索が食い違っていた。替えた後は、同じ突き合わせで
  WASM と Python 版の V3 探索が全 248 手で一致する。同じ種の探索の結果は前と変わる。
  golden は `tests/data/engine_golden.json` に改名し、V3 探索の記録だけを取り直した（合法手・入力・詰み探索の記録は
  同じ）。V3 探索の記録も全 OS で比べる。命令数は V3 探索が 0.982〜0.984 倍。
- 第三者チェック（Astra・Neon）の指摘で直したもの:
  - 診断用のビルドと一緒に消えていた中断後の復元の検査を、通常の native test に戻した。
    `RevealVerifiedSolver::search_state_restored()` を足し、ノード上限と決定的な途中キャンセルの後に、探索局面と
    めくりの sidecar が root に戻ること、同じ solver の解き直しが新しい solver と同じになることを確かめる。
    空になっていた `test_purchase_visit_diagnostics` は、計測によらない `split_root` の辺の上限の検査に置き換えた。
  - benchmark の比較から、出力されなくなった計測カウンタの分類（`instrumentation_enabled`・`*_oracle_failures`・
    measurement の一覧）とそのテストを消した。孤立したコメントと未使用の include も消した。
  - Zobrist の塩を `std::uniform_int_distribution` ではなく `std::mt19937_64` の出力そのものにした。値は変わらない
    （libstdc++ と同じ。libc++ でも一致を確かめた）。MSVC でも同じ値になる。
  - 資料の誤り: 混ぜ直しの `portable_shuffle` と同じなのは `shuffled_clone_portable` で、決定化の `shuffled_clone` ではない。

## 未出荷：CI に性能の検査を足す（2026-12-18）

GitHub の実行環境では実行時間が 10〜20% ぶれるので、ぶれない量を見る（`doc/performance_ci.md`）。

- ピークメモリの上限（`tests/test_resource_budget.py`、Linux）。V3 探索（dlsplendor の既定、サイトの既定）と詰み探索で、
  処理中のピーク RSS の増分が上限（2026-12-18 の実測のおよそ 1.35〜1.5 倍）を超えたら失敗にする。
- 命令数の新旧比較（`perf-instructions` ジョブ、`scripts/perf_instructions.py`）。比べる元と今の commit を同じジョブで
  ビルドし、cachegrind で V3 探索・詰み探索・ルール・符号化の命令数を比べる。+3% を超えたら警告する（失敗にはしない）。
  2a83cc1 と 881a07a の比較では、ルールの呼び出しが +1.7%、ほかは 0.99〜1.00 倍だった。
- 毎晩の並列テストのくり返し（`nightly-native-soak`）を `.github/workflows/nightly.yml` に移した。中身と時刻は同じ。
  push と pull request の CI 一覧に skipped として出なくなる。

## 未出荷：置き換え済みのものを消す（2026-12-18、第3次計画の段 1）

挙動は変えない（`tests/test_engine_golden.py` のビット一致層は同じ）。使う側（dlsplendor・splendorgui・bgasplendor など）は
どれも使っていないことを確かめた。移行の手段は用意しない。

- 旧 MCTS（48 枠・196 特徴の探索）を削除した。Python の `MCTS`・`MCTSConfig`・`MCTSNode`・`LeafRequest`・
  `InferenceResult`・`mcts_search`、共有木の並列と root 並列（`mcts_search_parallel_native`・
  `mcts_search_root_parallel_native`・`Parallel*`・`RootParallelSearchResult`）、C++ の `src/mcts*.h`（`mcts_v3.h` を除く）・
  `mcts_parallel_trace.cpp`・`bindings_mcts.cpp`、CMake の `CSPLENDOR_MCTS_LEGACY_TREE_RECORDS`・
  `CSPLENDOR_BUILD_PARALLEL_BENCHMARK` とその benchmark、旧 MCTS の native test・Python test、`perf_counters` の並列探索用の
  カウンタ、`benchmark_engine_hotpaths` の旧 MCTS・V1 の workload（`legacy_mcts`・`shared_tree`・`parallel_scheduler`・
  `root_parallel`・`action_mask`・`decode_apply`）とその引数。木探索は `V3SearchSession` だけになる。
- 行動の符号化 V1（48 枠、`ActionEncoderCpp`・Python の `ActionEncoder`）と V2（4869 枠、`ActionEncoderV2`）を削除した。
  `src/action_encoder.h`・`action_encoder_v2.h`、`encoding_schema.h` の `ActionSpaceV1`・`ActionSpaceV2`、
  `csplendor/action_space.py`、`csplendor/features.py`（`StateFeaturizer`。`StateEncoder.encode_numpy` を包むだけだった）も消した。
  V3（V5 の土台）・V5・196 特徴の `StateEncoder` は残す。ルールの検査で V1 を使っていたテストは V5 か合法手の符号へ移した。
- `solve_reveal_verified_root_split_cpp` を削除した。C++ の `RevealVerifiedSolver::split_root` は native test と benchmark が
  使うので残す。
- FastAPI の Web API（`csplendor.api.app` と、その service・store・presenter・replay・schema）、`web` extra、
  `doc/web_api.md` を削除した。`csplendor.api` の USI・SPN・KIFU の codec は残す。
- CI: 夜間の繰り返しは `parallel` のラベルの native test にした（`stress`・`replay` のラベルは旧 MCTS のものだけだった）。
  lint に `scripts` を加え、その既存の指摘を直した。
- 資料を今の実態（V5・3049 行動・316 次元・`V3SearchSession`）に合わせ、消したものだけを書いた資料
  （並列 MCTS・MCTS の高速化・行動空間 V2・Web API）を削除した。
- 第三者チェック（Astra・Neon）の指摘で直したもの:
  - 旧 MCTS の test と一緒に消えていた、OS によらない乱数（`portable_rng.h`）の固定値と決定化の再現性の検査を、
    native test `portable_rng_unit` として戻した。
  - `split_root` で貴族の選択が手番を終えることの検査を native test に移した（Python の束縛と一緒に消えていた）。
  - golden に、316 次元の入力のダイジェストを足した（2a83cc1 と同じ値）。
  - CI のサニタイザーと夜間の `ctest | tee` に `set -o pipefail` を付けた。これまで ctest が落ちても成功になっていた
    （直前の実行では全件通っていたので、隠れた失敗は無かった）。
  - `benchmark_engine_hotpaths` の `v3_selfplay` は返却フェーズで止まっていたので、V5 の `v5_selfplay` にした。
  - 符号化 benchmark の記録の版を 2 にし、測る項目が違う記録どうしの比較は誤りにした。
  - 消し残し（`tests/support/native_test.h`、benchmark の manifest にあった無い CMake option と PGO の比較軸、無い計測カウンタ名、`usi_kifu` の使われない
    正規表現・関数・型）を消した。
  - 資料: KIFU の旧 1 手表記は `parse_kifu_text` では展開しない（再生する側が `expand_usi_move` を呼ぶ）こと、
    `V3SearchSession.apply` などは NumPy 配列を複製せずに読むこと、V3 探索の `opponent_redeterminization`、
    V3 の行動空間が返却フェーズを含まないことを正しく書いた。README などに残っていた HTTP API の記述を消した。

English: removed the legacy 48-action MCTS (including shared-tree and
root-parallel search), the V1/V2 action encoders (`ActionEncoderCpp`,
`ActionEncoder`, `ActionEncoderV2`, `StateFeaturizer`),
`solve_reveal_verified_root_split_cpp` and the FastAPI web API. Behaviour of
the kept engine is unchanged; `V3SearchSession` is the only tree search.

## 未出荷：詰み探索の判定の誤りを直す（2026-12-18）

第3次リファクタリング計画 §4 の 1〜3 と、その後の別のレビューで見つかった攻め側の手の固定の誤り。
`tests/test_mate_brute_force.py` の総当たり（通常の遷移、深さ 2 を含む）と突き合わせた。

- 守り側の最終応手カットは、千日手の判定区間に 3 回出た局面があるときは使わない。守り側が 4 回目で引き分けにできる局面を
  PROVEN にしていた。
- 攻め側の手が固定された節点（根の `required_root_action`、候補手順の strict prefix）では、最終ラウンドの直接判定と全手の
  展開を使わない。固定した手で勝てなくても別の手で勝てれば PROVEN を返していた。
- 証明 DAG の最終ラウンドの要約節点が、返却待ちに入る手で作成を中断していた。返却と続く貴族選択を終局までたどる。
- 攻め側の手の固定（`doc/mate_usage.md`「攻め側の手の固定」）:
  - 根は探索の入口が明示する。経路が空の節点を根とみなしていたので、`required_root_action` を付けると主手順が途中で
    切れ、証明 DAG の作成が失敗していた（上の修正で入った誤り）。
  - strict prefix の i 番目の手は攻め側の i 番目の手番の最初の決定だけを固定し、同じ手番の返却・貴族選択は固定しない。
    以前は保留の決定にも同じ手を要求して詰みを見逃していた。`scripts/dfpn_mate_solver.py` も候補手順から各手番の
    最初の決定だけを渡す。
  - 守り側の最終応手カットは、次の攻め側の手番が prefix で固定されていれば使わない。固定した取得の手のあとでも
    攻め側が勝つ購入を指せるとみなして PROVEN を返していた。
  - C++ の `RevealVerifiedSolver::solve` は、攻め手を固定・制限した探索のあと厳密表の反証を除く。同じ解決器で続けて
    `solve_reusing_exact_cache` を呼ぶと、固定の下の反証を読んでいた（Python からは届かない）。

- C++ の `RevealVerifiedSolver::solve` は、`exhaustive_attacker_actions=False`（攻め手の候補の絞り込み）の探索でも、
  終わった時点で厳密表の反証を除く（同じ解決器の `solve_reusing_exact_cache` に絞った探索の反証が残っていた）。
English: mate-search verdict fixes. The defender's last-reply cut no longer
proves a node whose repetition window holds a position three times; a
final-round root honours `required_root_action` (and strict preferred
prefixes); the final-round proof DAG follows a pending token return. The
search root is now explicit (re-searches for the line and the proof DAG no
longer count as the root); a strict prefix fixes only the first decision of
each attacker turn; the last-reply cut is not used when the next attacker
turn is fixed; `RevealVerifiedSolver::solve` forgets refutations made with
fixed or restricted attacker moves.

## 未出荷：V3 探索の不具合を直す（2026-12-18）

- めくれの列挙で全部のめくれが終局（または再利用した木で評価済み）だった探索は、評価の行を作らないのに 1 行と数えて
  いたため、予算を残して空のバッチを返すことがあった。行を作らない探索は数えず、`collect()` は予算が残る限り続ける。
  `chance_enumeration_depth=0`（dlsplendor とサイトの既定）では起きない。
- `set_root_visit_floor`: root がまだ評価されていない新しい木では、root の評価に使う 1 回を残りから引いて検査する
  （予算 1・下限 1 を受け付けて訪問 0 になっていた）。評価待ちの葉の分も引き、合計は 64 ビットで数える（巨大な指定が
  あふれて通っていた）。root で合法でない行動 ID は `ValueError` にする（黙って無視していた）。
- `advance_game`: 支払いモード・補充モードが前の root と違う局面では木を再利用しない（合法手が変わり、合法手が候補から
  消えることがあった）。

English: V3 `collect()` no longer returns an empty batch while budget remains
(chance enumeration whose reveals are all known), root visit floors reserve
the root's own evaluation of a new tree and reject illegal ids, and
`advance_game` does not reuse a tree across payment/refill modes.

## 未出荷：C++ 版の df-pn を削除（2026-12-18）

- 詰み探索の `algorithm="dfpn"` を削除した（オーナーの判断）。2026-11-07 の計測で深さ3〜4 は DFS の 0.64〜0.87 倍の
  速さで、手の生成・カットを DFS と共有するので DFS の判定の独立な検査にもならないため。
- `solve_reveal_verified_mate_cpp` と `search_reveal_verified_mate_depths` の引数 `algorithm`・`dfpn_table_bytes`、
  統計の `dfpn_*`、`resolve_search_table_caps`（`resolve_max_memo_states` と同じになるため）を削除した。C++ の
  `RevealVerifiedSolver::set_algorithm`・`set_dfpn_table_bytes`・`dfpn_stats` と `src/dfpn_mate_solver.h` も削除した。
- DFS の結果（判定・ノード数・主手順）は変わらない。詰み問題集の CLI（`scripts/dfpn_mate_solver.py` など）は名前のまま
  DFS で動く。

English: the C++ df-pn mate search (`algorithm="dfpn"`, `dfpn_table_bytes`,
`dfpn_*` stats) and `resolve_search_table_caps` are removed. Use
`resolve_max_memo_states`. DFS results are unchanged.

## 未出荷：V3 探索の上限を後から延ばす（2026-12-17）

- `V3SearchSession.extend_budget(slot, num_simulations)` で、始めた探索の上限（合計の回数）を上げ、同じ木を続けて読める。
  各段でちょうど止まる。今の上限より小さい指定は `ValueError`、評価待ちの葉がある間とロールアウト開始後は `RuntimeError`。
- `set_root_visit_floor` の合計の検査を、上限ではなく残り（上限 − 済んだ回数）と比べるようにした。探索の途中で残りを
  超える下限を付けると `ValueError` になる（開始直後は変わらない）。エラーのときは前の下限を残す。

English: `V3SearchSession.extend_budget(slot, num_simulations)` continues a
search to a larger total budget on the same tree. Root visit floors are now
checked against the remaining budget.

## 未出荷：貴族 10 種類での対局開始（2026-12-17）

- `Game(seed, noble_pool=10)` で、貴族 5（白4・赤4）と 11（青3・緑3・黒3）を配らない対局を始められる。貴族が 10 種類の
  エンジンとの比較用。既定は 12 のままで、既存の種の対局は変わらない。10 と 12 以外は `ValueError`。
- 12 枚を混ぜた列から 2 枚を飛ばして先頭の 3 枚を取るので、カードの並びは 12 のときと同じ。貴族の ID・行動 ID・状態の
  符号化・スナップショットの形式は変えていない。指定は局面に残らないので、種から作り直すときは同じ値を渡す。

English: `Game(seed, noble_pool=10)` starts a game that never deals nobles 5
and 11. The default stays 12 and existing seeds are unchanged.

## 未出荷：CI の定期実行を opentelemetry の非推奨警告で落とさない（2026-12-14）

- Python 3.10 の CI が収集で 4 件エラーになっていた。3.10 で入る最新の fastapi（0.162.x）が、opentelemetry-api 1.46 で
  非推奨になった `opentelemetry._logs` を読み、`-W error` で例外になるため（新しい fastapi は読まない）。
- 警告の扱いを CI の `-W error` から `pyproject.toml` の `filterwarnings` に移し、この警告だけを無視する（コマンドラインの
  `-W error` は設定ファイルの無視より優先されるため）。手元の `python -m pytest` も CI と同じく警告をエラーにする。

English: warnings-as-errors now lives in `filterwarnings` in pyproject.toml,
which ignores the opentelemetry._logs deprecation that fastapi 0.162.x (the
newest for Python 3.10) triggers with opentelemetry-api 1.46.

## 未出荷：USI 仕様の英語版（2026-11-29）

- `doc/USI.md` の英語版 `doc/USI.en.md` を足し、両方の先頭に互いへのリンクを置いた。英語版 README の USI 仕様のリンクと
  `doc/index.md` から英語版にも辿れるようにした。仕様の中身は変えていない（コードブロックは訳した注釈を除いて同じ）。
  USI の色の並びを照合するテストは英語版も読む。

English: adds `doc/USI.en.md`, an English translation of the USI
specification, with language links at the top of both versions.

## 未出荷：README を公開向けに整える（2026-11-14）

- README の速度ベンチマークを、旧版との比較をやめて現行版（main `e361b6e`）の測定値だけにした。測定条件と再現手順は
  `doc/performance_benchmarks.md` の「2026-11-14: 現行版の測定」。Python 側の計測を `scripts/benchmark_readme.py` にした。
  表は主な7処理に絞り、Ryzen 9 7900X / Linux で最後に測った値（2026-08-30〜10-04、当時の版）の列を並べた。
- USI の正式名称（Universal Splendor Protocol）を README に書き、存在しない `kuboyoo/usi` を指していた仕様のリンクを
  このリポジトリの `doc/USI.md` に向けた（README・英語版・`doc/index.md`・`doc/architecture.md`）。`doc/USI.md` に千日手の
  引き分けを書き、USI の色の並びを照合するテストは隣の usi の clone ではなく `doc/USI.md` を読むようにした（常に実行される）。
- README の2人用ルールの表に千日手（同一局面の4回目で引き分け）と `board.end_reason` を足し、英語版 README に V5 と千日手を書いた。
- `scripts/benchmark_engine_hotpaths.cpp` がビルドできなくなっていたのを直した（置換表のキーの `depth` が関数になった）。
  `midgame_250` fixture の合法手数の照合を、公開予約が返却を含まなくなった後の 190 件にした（局面の hash は同じ）。

English: The README benchmark section now lists current measurements only
(main `e361b6e`), reproducible with `scripts/benchmark_readme.py` and
`scripts/benchmark_engine_hotpaths.cpp`. The rules table documents the
fourth-occurrence repetition draw and `board.end_reason`. The native hot-path
benchmark builds again, and its `midgame_250` fixture expects 190 legal actions.

## 未出荷：詰み探索を C++ の中で並列にする（2026-11-08）

- `solve_reveal_verified_mate_cpp(jobs=N)`（C++ は `RevealVerifiedSolver::set_jobs`）で、深さ 3 以上の DFS を N スレッドで
  解く（`doc/parallel_search_design.md` 第 2 節、`doc/mate_usage.md`「並列の詰み探索」）。root の手 × めくれと、その下の
  手 × めくれを仕事にして訪問順に配り（節点と手の 2 番目以降の子は最初の子が返ってから）、OR の証明・AND の反証で
  兄弟の仕事を階層化した取り消し token で止める。置換表は全スレッドで 1 組（`ConcurrentFlatMemoTable`。状態バイトの
  CAS で書き、完成後は不変、`FlatMemoTable` と同じはしごで伸長し、ピークは 2 表で約 209 バイト/件、上限で flush）。`jobs=1`（既定）は従来とビット単位で同じ、`jobs=0` は
  `default_mate_jobs()`（`CSPLENDOR_MATE_JOBS`、なければ clamp(物理コア − 2, 1, 8)）。返り値に使ったスレッド数 `jobs`、
  関数 `physical_core_count()`・`default_mate_jobs()` を足した。WASM（pthreads なし）は常に 1 スレッド。
- 1 スレッドの DFS でも、めくれを 1 つも適用できなかった手を（空の AND として証明にせず）未決にした（並列と同じ）。
  そのような手がある局面では `jobs=1` の結果も以前の版と変わり得る（ランダム終盤 3,012 ケースでは同一）。
- 計測（BENCH 厳密探索）: 深さ4 は 1.34 秒 → 8 スレッド 0.32〜0.35 秒、深さ5（詰み）は 424 秒 → 60 秒。ランダム終盤
  3,012 ケースと深さ4 の 352 ケース・BENCH で判定が 1 スレッドと全件一致。詰め問題 143 局面で 150 ms・1 秒上限の
  詰み発見数は 1 スレッド以上（135 → 135、138 → 140）。

- 深さ掃引（`search_reveal_verified_mate_depths` / `_anytime`）と `MateSearchSession` の `jobs` は、各深さの C++ の探索に
  そのまま渡すようにし、Python の root 分割（`_solve_depth_parallel`・`_solve_parallel_branch`・
  `_solve_positive_portfolio`、`ThreadPoolExecutor`、引数 `parallel_min_branches`、結果の `attempts[i]["parallel"]`）を
  削除した。各試行は `attempts[i]["jobs"]`（使ったスレッド数）を持つ。`jobs=0` は `default_mate_jobs()`（以前は論理 CPU 数）。
- `ExactMateSearchConfig.jobs` と `RootMateProbeConfig.jobs`（既定 1）を足した。
- メモリ予算の API から `jobs` を除いた（`solver_memory_budget_bytes(available_bytes)`、
  `resolve_max_memo_states(max_memo_states, memory_budget_bytes)`、`resolve_search_table_caps(..., memory_budget_bytes)`）。
  共有表は 1 組なので予算をスレッド数で割らない。

English: `solve_reveal_verified_mate_cpp(jobs=N)` runs depth-first searches of
depth 3 or more on N threads over one shared transposition table (same
verdicts; `jobs=1` is the serial search bit for bit, `jobs=0` picks
`default_mate_jobs()`).

## 未出荷：C++ 版 df-pn 詰み探索を併設し、Python 版 df-pn を削除する（2026-11-07）

- `solve_reveal_verified_mate_cpp(algorithm="dfpn", dfpn_table_bytes=...)` と
  `search_reveal_verified_mate_depths(algorithm="dfpn", dfpn_table_bytes=...)` で、DFS と同じ AND/OR グラフ（手の生成・順序、めくれ、深さ、
  各カット）を証明数・反証数で展開する df-pn を選べる（`src/dfpn_mate_solver.h`、`doc/mate_dfpn_cpp_design.md`）。
  既定は `"dfs"` のまま。決着した節点は DFS と同じ表と項に入るので、主手順・証明 DAG は DFS のコードで作られる。
  未決着の値は容量固定の df-pn 表（`dfpn_table_bytes` バイト以下、伸長の一時領域を含む。work 最小を置換）に置く。
  既定の 0 は自動で、探索のメモリ予算の 1/4 を df-pn 表に、残りの 3/4 を決着表の件数（`max_memo_states=0` のとき）に
  割る（`resolve_search_table_caps(max_memo_states, dfpn_table_bytes, algorithm, memory_budget_bytes, jobs)` を足した）。
  深さ掃引は `jobs` で割った予算から両方を決めて全深さ・全枝に渡す。`MateSearchSession` と anytime 探索は DFS のまま。
  統計に `dfpn_expansions`・`dfpn_table_stores`・`dfpn_table_replacements`・`dfpn_table_bytes` を足した（DFS では 0。
  `legal_moves` などの数え上げは df-pn では再展開を含む）。
- DFS の守り側の反証の項の代表めくれを、最初のめくれから反証しためくれに改めた（df-pn と同じ）。判定・詰みの証明 DAG は
  変わらず、不詰みの主手順だけが変わり得る（ランダム終盤 3,012 ケースで 98 ケース。ノード数は同一）。DFS と df-pn の
  主手順は同じケースで全て一致した。
- `MateSearchAlgorithm` と `DfpnSearchStats` は `src/solver_types.h` に置き、公開ヘッダ `reveal_verified_solver.h` は
  `dfpn_mate_solver.h` を含まない。
- 計測（1 スレッド）: ランダム終盤 4,016 ケース（3 系統の seeds × 攻め側 2 × exact/blank × 深さ 1〜4）で DFS と判定の
  食い違い 0・未決 0。速さは DFS の 0.7〜0.9 倍（詰みのある局面の深さ4 で exact 0.87、blank 0.72）で、既定は変えない。
- Python 版 df-pn（`scripts/dfpn_mate_solver.py` の `DFPNMateSolver`、並列 root worker、`solve_game_dfpn`、
  `scripts/dfpn_table.py`・`scripts/dfpn_proof.py`、`DFPNStats`、DFPN 証明木の KIFU 化 `proof_tree_to_kifu_text` /
  `write_mate_kifu`）と、CLI の DFPN モード（`--max-depth` と枝刈りオプション、`--kifu-dfpn`、`--progress`）を削除した。
  CLI は常にめくれ検証（旧 `--reveal-verified`、フラグは削除）か `--visible-only-winner` で動く。
  `dfpn_mate_solver.py --kifu-output mate.kifu` の KIFU と `generate_mate_puzzles.py` の `strategy.json` は削除前と
  同一の出力（日時を除く）。重複していた古いルートの `SOLVER.md` を削除し、`doc/SOLVER.md` を現行の CLI に合わせた。
  `scripts/benchmark_solvers.py` の Python DFPN の負荷は C++ の df-pn（`native_dfpn`）に置き換えた。

English: adds a C++ df-pn mode (`algorithm="dfpn"`) to the reveal-verified
mate search; verdicts match the depth-first search on 4,016 random endgame
cases, but it is 10-30% slower, so the default stays `"dfs"`. The Python
DFPN solver and the CLI's DFPN mode are removed; `--kifu-output` and puzzle
`strategy.json` outputs are unchanged.

## 未出荷：探索の表の上限を端末の空きメモリから決める（2026-11-07）

- 詰み探索・準詰み・visible-only の表の上限 `max_memo_states` の既定を 0（自動）にした。探索の開始時に1回だけ、空きメモリ
  （Linux は `MemAvailable` と cgroup v2 の `memory.max − memory.current` の小さい方、macOS は `host_statistics64`、Windows は
  `GlobalMemoryStatusEx`）の 1/4 を 64 MiB〜2 GiB に挟んでジョブ数で割った予算を、1 件 256 バイトで件数にする。空きメモリが
  取れなければ 512,000,000 バイト（200万件、従来の固定の既定と同じ）。WASM は 256 MiB。正の `max_memo_states` はそのまま使う
  （無制限の 0 は廃止）。`src/solver_memory_budget.h`、`doc/mate_usage.md` の「探索のメモリ予算」。
- `DEFAULT_MAX_MEMO_STATES` を削除し、`available_memory_bytes()`、`solver_memory_budget_bytes(available_bytes=None, jobs=1)`、
  `resolve_max_memo_states(max_memo_states=0, memory_budget_bytes=0, jobs=1)` を足した。`RootMateProbeConfig`・
  `NearMateSearchConfig`・`ExactMateSearchConfig` に `memory_budget_bytes`（0 = 自動。WASM の呼び出し側が渡す）を足し、
  `solve_visible_only_winner_cpp` に `max_memo_states` を足した（visible-only の 3 表は従来は上限なし）。
- 深さ掃引（`search_reveal_verified_mate_depths` / `_anytime`）と `MateSearchSession` は呼び出しの開始時に `jobs` で割った
  件数を決め、全深さ・全枝に同じ値を渡す。`root_mate_probe` の終盤の厳密探索の件数は、ノード上限があるときはそれ以下
  （従来は `max(1, max_nodes)` で、ノード上限 0 のとき 1 件だった）。
- 計測（69bd2fb との比較）: ランダム終盤 3,024 ケースの判定・主手順・ノード数は同一。BENCH 深さ5 の 3,000万ノードは
  28.6 秒 → 23.5 秒（200万件）/ 24.8 秒（自動 839万件）、2,500万ノードの RSS のピークの増分は 527 MB → 395 MB / 1,724 MB。

English: the default table cap (`max_memo_states=0`) is now derived once per
search from the free memory (a quarter, clamped to 64 MiB..2 GiB, split
across jobs; 512 MB when unknown, 256 MiB on WASM). `DEFAULT_MAX_MEMO_STATES`
is gone; `memory_budget_bytes` lets the WASM caller pass a budget.

## 未出荷：証明の移植の表に上限を付ける（2026-11-07）

- 証明の移植の表（`line_proofs_` / `line_refutations_`）を `src/solver_line_table.h` の `LineTable` にし、上限を付けた。
  容量は 65,536 スロットから倍々に伸び、`max(65536, bit_floor(max_memo_states))` スロット（200万件で 16 MB）で止まる。
  探査は家から 8 スロットの窓に限り、上限では家のスロットを新しい項で上書きする（`doc/mate_usage.md` の「移植の表の上限」）。
  順序付けだけなので判定・証明は変わらず、上限に届くまではノード数も同じ。
- 計測: BENCH 深さ5 の 2,500万ノード（置換表 200万件）で RSS のピークの増分が 583 MB → 395 MB（69bd2fb は 527 MB）。

English: bounds the proof-transplant tables (16-byte slots, capacity capped at
bit_floor(max_memo_states), overwrite at the cap). Verdicts are unchanged; the
BENCH depth-5 peak RSS increase drops from 583 MB to 395 MB.

## 未出荷：詰み探索に攻め側の2手の到達上界による反証（reach cut）を入れる（2026-11-07）

- 最終ラウンドでない局面で攻め側の手番、残り2手、保留の決定なしの節点で、攻め側が自分の2手番で到達できる点の上界 U を
  守り側の最終応手カットの D2 と同じ関数（`two_move_reach_at_least`、旧 `defender_two_move_reach_at_least`）で計算し、
  U < 15 なら手を作らずに REFUTED にする（`doc/mate_usage.md` の「攻め側の2手の到達上界による反証」に健全性の根拠）。
  反証だけを足すので PROVEN の集合・証明 DAG・主手順は変わらず、反証された部分木を省く分だけノード数が減る。統計
  `reach_cut_refutations` を足した（golden digest はこのキーの追加と、seed7_d2 fixture が root で反証されるようになった
  こと（25 → 1 ノード）で変わる）。適用先はめくれ検証の解決器（厳密・blank）。準詰み・visible-only は従来どおり。
- 計測（1 スレッド、置換表 200万件、8c16782 との比較）: ランダム終盤では効果が大きく、seeds 2000〜2099 の 1,164 ケースで
  合計ノード 130.4万 → 84.0万（深さ2 で 55〜66%、深さ3 で 54〜71%）、360 ケースで 40.2万 → 23.8万、判定と詰みの主手順は
  全て一致。BENCH（攻め側が 5 点で 2 手の到達上界が 15 を下回ることが少ない）では深さ4 が 150.9万 → 148.5万ノードと
  ほぼ変わらず、深さ5 は 240 秒でも未決のまま。

English: refutes an attacker node with two moves left, without generating
moves, when an upper bound on the attacker's points after two of its turns
(the same bound as the last-reply cut's D2) stays below 15. Proofs, proof
DAGs and lines are unchanged; random endgames use 36-41% fewer nodes.

## 未出荷：詰み探索の最終ラウンドの直接判定を置換表の前に行う（2026-11-07）

- 攻め側の最終手のあとの守り側の節点（最終ラウンド、P1 の手番、保留の決定なし）を守り側の全手の到達点から直接決める
  `resolve_final_round_direct` を、局面のハッシュ・置換表の参照・経路の確認より前に行い、決まった節点は置換表に保存しない
  （`doc/mate_usage.md` の「最終ラウンドの直接判定の前置き」）。判定は盤面だけから数十回の比較で済み、項の挿入と表の占有の
  方が高い。証明 DAG と frontier は、表に項のない最終ラウンドの節点を直接判定で確かめてから従来どおり全応手を展開する。
  判定・主手順・証明 DAG・ノード数は変わらず、`memoized_states` と `memo_hits` が減る（golden digest の 4 fixture は
  最終ラウンドの節点を持たないので不変）。
- 計測（1 スレッド、置換表 200万件、直接生成 7a58614 との比較）: BENCH の厳密探索は深さ4 が 1.73 → 1.66 秒（150.9万ノード、
  保存 73.4万 → 69.8万件）、深さ5 の 60 秒で訪問できたノードは 5,597万 → 6,388万（+14%。47791b9 からは 4,453万 → 6,388万、
  +43%）。ランダム終盤 360 + 1,164 ケースで判定・ノード数・主手順が全て一致。

English: final-round nodes decided by the direct rule are resolved before the
hash and the transposition table and are no longer stored; the proof DAG and
the frontier re-check such nodes directly. Results are unchanged.

## 未出荷：詰み探索の最終手の直接生成（2026-11-07）

- 最終手カットの節点（最終ラウンドでない局面で攻め側の手番、残り1手）で、全合法手を作ってから 15 点に届く手に絞るのを
  やめ、15 点に届く購入（予約札・公開札）の全支払いパターンを合法手生成と同じ列挙（`MoveGenerator::emit_card_purchases`）
  で直接作る（`for_each_winning_last_move`、`doc/mate_usage.md` の「最終手の直接生成」）。貴族選択待ち・返却待ちと、
  購入以外の手でも 15 点に届く節点は従来どおり全手を作って絞る。作られる手の集合と順序は従来と同一で、判定・証明 DAG・
  主手順・ノード数・`legal_moves`・golden digest は変わらない。適用先はめくれ検証の解決器（厳密・blank）と準詰み。
- C++ 単体テスト（`tests/solver_components_unit.cpp`）で、ランダム局面 1,000 以上について直接生成と「全手を作って絞る」
  結果が一致することを確かめる。
- 計測（1 スレッド、置換表 200万件、47791b9 との比較）: BENCH の厳密探索は深さ4 が 2.07 → 1.73 秒（ノード数は同じ
  150.9万）、深さ5 の 60 秒で訪問できたノードは 4,453万 → 5,597万（+26%）。ランダム終盤 360 + 1,164 ケースで判定・
  ノード数・主手順が全て一致。

English: generates the attacker's winning last moves directly (the purchases
that reach 15 points, with the move generator's payment patterns) instead of
generating every legal move and filtering. Same move set and order, so every
result is unchanged; BENCH depth 4 runs in 1.73 s instead of 2.07 s.

## 未出荷：詰み探索の守り側の最終応手カット（2026-11-07）

- 守り側の手番で攻め側の残りが1手の節点（最終ラウンドでなく、守り側に貴族選択・返却が残っていない）で、守り側がどう応じて
  も攻め側が次の手番で勝つことを応手を作らずに判定し、成り立てば PROVEN にする（`doc/mate_usage.md` の「守り側の最終応手
  カット」）。判定は、守り側の1手で変わらない攻め側の持ち物（トークン・ボーナス・予約札）から保証できる手番終わりの点
  S\*（守り側は公開札を高々1枚、貴族を高々1人しか取れない）と、守り側の1手・2手の到達点の上界 D1・D2（銀行を無視した
  取得、補充が起こりうる段の全未知札、貴族2人）の比較で、結果は厳密なまま。厳密探索と blank 探索の両方に入れ、証明 DAG は
  このカットで証明された節点の応手を列挙して個別に証明し、主手順は代表の応手を進んでその先を一時的な表で探索して続ける。
  統計 `last_reply_cut_attempts` / `last_reply_cut_proofs` を足した（golden digest はこの2キーの追加だけで変わり、他の
  全フィールドは同じ）。
- 層ごとの計測（BENCH 深さ5）で、残り攻め手数 1 以下の層が時間の 93% を占め、守り側 d=1 の証明される節点（展開の 10%）が
  その子（攻め側 d=1 の 75%、守り側 d=0 の大半）を生むことが分かったのが根拠。
- 計測: BENCH の厳密探索は深さ4 が 233.8万 → 150.9万ノード・3.4 → 1.9 秒、深さ5 は 240 秒では両方とも未決。ランダム終盤
  360 ケースで判定の食い違いなし、未決 5 → 0、合計ノード 128.1万 → 40.1万。
- `tests/test_mate_blank_dominance_cut.py` の blank 意味論の数え上げは、守り側の応手が列挙されることを前提にしていたので、
  カットが成立しない守り側の脅威（銀行が空で実際には買えない札）を fixture に足した。`tests/test_root_mate_probe.py` の
  厳密な終盤探索の参照テストは、blank 探索が同じ予算で詰みを出すようになったので終盤予算を 2,000 → 1,000 ノードにした。

English: adds the defender's last-reply cut to the reveal-verified mate
search: a defender node with one attacker move left is proven without
generating the replies when the attacker's guaranteed turn-end score (from
cards the defender cannot take away) beats upper bounds on the defender's
one- and two-move reach. Exact results are unchanged; BENCH depth 4 runs in
1.9 s instead of 3.4 s and random endgames use 31% of the nodes.

## 未出荷：詰み探索のめくれ節点の blank 支配カットと blank 意味論の修正（2026-11-07）

- 厳密探索（`exact_reveal_search=True`）のめくれ節点で、最初の具体めくれを証明したあと、残りのめくれを blank の子局面
  1回の探索でまとめて証明する（blank 意味論は守り側に多く、攻め側に少なく許すので、blank で PROVEN なら全ての具体
  めくれで PROVEN。`doc/mate_usage.md` の「blank 意味論の支配」）。blank の子が証明できなければ従来どおり列挙する。
  主手順は最初の具体めくれを通る。証明 DAG・frontier・root 分割・準詰みは使わない。統計 `blank_cut_attempts` /
  `blank_cut_proofs` を足した（golden digest はこの2キーの追加だけで変わり、他の全フィールドは同じ）。
  計測: BENCH 局面の exact 深さ3 が 32,609 → 11,845 ノード、深さ4 が 240 秒・3.87億ノードで未決 → 242万ノード・3.5 秒で
  不詰みを確定。ランダム終盤 360 ケースで判定の食い違いなし、未決 31 → 5、合計ノード 558万 → 128万。
- blank 意味論（公開札だけの探索・anytime の正の証明）の山札を実際と一致させた（P3）: 山札予約の候補に blank の枡へ
  消費された札を含め（配列にない候補は山札の一番上と入れ替えて予約する）、oracle 手（blank の枡の札の購入・予約）は
  実際の補充と同じく山札を1枚消費する。これまでは消費された札が候補から落ち、oracle 手の後に山札の枚数が実際より
  多くなり、oracle で取った札が配列に残って山札予約の候補が空になる（探索が未決で止まる）ことがあった。
- blank の置換表は探索ごとに捨てる（`MateSearchSession` が持ち越すのは厳密表だけ）。

English: adds the blank dominance cut to the exact reveal-verified search
(after the first concrete reveal of a refill is proven, one blank/oracle
search covers the remaining reveals), and makes the blank semantics' deck
faithful (deck-reserve candidates include cards consumed into blank slots;
oracle moves consume a deck card).

## 未出荷：詰み探索の最終手カット（2026-11-07）

- 最終ラウンドでない局面で攻め側の残りが1手のとき、手番の終わりに15点に届く手（購入＋貴族、`VISIT_NOBLE`、
  すでに貴族の条件を満たしている場合のその他の手）だけを展開し、無ければ手を作らずに反証する。めくれ検証・
  visible-only・準詰みの各探索に入れた。結果は厳密なまま。BENCH 局面では exact 深さ3 が 133万 → 3.3万ノード、
  visible-only の5手詰めが 149万 → 36万ノード、準詰み深さ2 が 300万ノードで未決 → 1,140 ノードで決着。
  ランダム終盤 360 ケースで判定は変わらない。点数の計算は `src/solver_win_threshold.h` にまとめた。

English: adds the exact last-move cut (the attacker's last move outside the
final round must end the turn at 15+ points) to the reveal-verified,
visible-only and near-mate searches.

## 未出荷：詰み探索の不具合3件の修正と置換表の既定上限（2026-11-07）

- visible-only ソルバー（`solve_visible_only_winner_cpp`、`--reveal-verified` の候補探索）が、反復窓が
  8局面を超える局面からの探索で PASS に出会うと `abort()` していたのを直した。`RepetitionWindow` の代入は
  確保済みの領域を縮めない。
- 貴族選択（`VISIT_NOBLE`）で攻め側の手番が終わるとき、root の並列分割・`expand_mate_frontier`・証明 DAG の
  深さが減っていなかったのを直した。貴族選択待ちの root から `jobs > 1` の深さ掃引が詰み手数を1手短く
  報告していた。深さの規則は探索本体と同じ1か所（`child_depth`）にまとめた。player1 が攻め側で最終ラウンドの
  貴族選択を通る証明 DAG が `complete=False` になっていたのも同じ規則で直った。
- `NativeMateSearchSession` で、攻め手を削る探索（`no_take_probe`、`attacker_restrict_top_k > 0`）の反証が
  持ち越され、その後の全手の探索が詰みを見逃していたのを直した。制限つきの探索の後は反証を表から除く。
- 詰み・準詰みの置換表の上限 `max_memo_states` の既定を 0（無制限）から `DEFAULT_MAX_MEMO_STATES`
  （200万件、約 180 MB）に変えた。0 を渡すと従来どおり無制限。session が持ち越す表は探索前に上限の半分以下に
  切り詰め、次の探索の最初の保存で持ち越しが全部消えないようにした。

English: fixes a visible-only solver abort (repetition window lost capacity on
move-assignment), VISIT_NOBLE depth labels in root split/frontier/proof DAG
(parallel sweeps reported mates one move short), restricted refutations
poisoning NativeMateSearchSession, and caps mate transposition tables at
DEFAULT_MAX_MEMO_STATES (2M) by default.

## 未出荷：探索木の辺を 16 バイトにし、スナップショットからまとめて符号化する（2026-11-07）

- V3 探索の辺（`Edge`）を 20 バイトから 16 バイトにした。決定節点だけが使うノイズ前の事前確率と、chance 節点だけが
  使う列挙値を同じ 4 バイトに重ねる。探索結果と `root_clean_priors()` はビット単位で同じ。
- `StateEncoder.encode_snapshots(data, offsets, players, ...)` を足した。スナップショットの列を `V3SearchSession` の葉と
  同じ並びの特徴量にまとめて符号化する（GIL を解放）。学習の replay buffer が特徴量ではなくスナップショットを持てる。
  V3 探索の葉の符号化も同じ関数（`StateEncoder::append_model_input`）を通る。

English: V3 search edges shrink from 20 to 16 bytes (the decision-only clean
prior and the chance-only enumerated value share one slot; results are
bit-identical). New `StateEncoder.encode_snapshots` batch-encodes game
snapshots in the V3 leaf layout, so a replay buffer can keep snapshots
instead of features.

## 未出荷：V3 探索の木の再利用で未到達の部分木を解放する（2026-10-31）

- `V3SearchSession.advance_game()`（`GameSearch::try_advance`）が再利用に成功したとき、新しい root から辿れる節点だけを
  新しい配列に幅優先順（root が 0）で詰め直し、`Edge::child` を付け替えて古い配列を解放する。これまでは root の添字を
  移すだけで、選ばれなかった手の部分木が 1 局の間ずっと残り、6,400 探索の自己対局でメモリが増え続けていた。
- 探索結果（root の訪問数・行動価値・事前確率・root 価値・乱数の消費）は詰め直す前（a00c5f2）とビット単位で同じ
  （`tests/data/v3_reuse_golden_a00c5f2.json`）。`node_count()` は再利用直後に新しい root の部分木の大きさになる。

English: tree reuse in the V3 search now compacts the node array to the new
root's subtree (breadth-first renumbering) and releases the rest; search
results are bit-identical to a00c5f2.

## 未出荷：レビューで見つかった6件の不具合の修正（2026-10-20）

- `V3SearchSession.apply()` は `offsets` が 0 から始まり、行ごとに増え（合法手0の行を拒否）、`legal_ids` の長さで
  終わることを、木に触れる前に確かめる（違反は `ValueError`）。不正な先頭値や合法手0の rollout 行が配列外の
  読み出しになっていた。C++ の `Session::apply` は
  合法手 ID の総数を受け取る。
- 空のバッチの `apply()` が `num_threads >= 2` で `ValueError: vector::reserve` になっていたのを直した（何もしない）。
- 木の探索予算をその回の `collect()` の中（終局・深さ打ち切りの逆伝播）で使い切った対局も、同じ `collect()` で
  rollout を始める。空のバッチで止める実行ループで rollout が抜け落ちていた。
- `near_mate_search`: `no_take_probe=True` で閾値を満たせなかった問い合わせは反証にしない（`verdict` は
  `inconclusive`、上限は下げず、詰みが無ければ `stop_reason` は `restricted_probe_exhausted`）。確率1の局面を
  「75%未満」と報告していた。
- 準詰み探索の攻め方の root も終局・深さの共通判定を通す。深さ 0 で勝率1、勝って終わった局面で勝率0を返していた。
- `root_mate_probe` と `MateSearchSession` で温めの時間上限 0（独自の上限なし）が下位の探索に「無制限」として渡り、
  全体の締め切りを越えていたのを直した。時間上限があれば常に締め切りの残りから正の時間を渡す。

English: fixes six review findings — offset validation in V3SearchSession.apply
(out-of-bounds read), empty-batch apply with threads, rollouts starting in the
collect that finishes the tree, restricted near-mate misses no longer lowering the
upper bound, terminal/depth rules at the attacker root of the near-mate search,
and an uncapped warm start no longer ignoring the shared deadline.

## 未出荷：V3 探索のサンプル型 chance 節点の漸進的拡幅（2026-10-20）

- `V3SearchConfig` に `chance_widening_base`（C）と `chance_widening_alpha`（α）を足した（既定はどちらも 0）。両方が正のとき、
  サンプル型 chance 節点が持つ結果の子を k(n) = ceil(C · n^α)（n は節点の訪問数、評価待ちの仮訪問を含む）に抑える。
  世界がめくる次のカードが既存の子でなく子の数が k(n) 以上なら、行動の前に `force_next_draw` で訪問数が最少の既存の子の
  カードを山札の先頭に置く。値の集計は変えない。列挙済みの chance 節点と `merge_own_deck_reveal` で分岐しない予約には効かない
  （`doc/mcts_v3.md`）。
- どちらかが 0 なら無効で、探索の出力は従来とビット単位で同じ（`tests/test_mcts_v3.py` が aaa9578 の出力を固定している）。
  負の値は `V3SearchSession` の構築で `ValueError`。`stats()` に強制回数 `chance_widenings` を足した。

English: V3 search gains progressive widening of sampled chance nodes
(`chance_widening_base`, `chance_widening_alpha`; both default 0 = off and
bit-identical to before). A chance node keeps at most ceil(C · n^α) revealed-card
children; a world about to reveal a card outside that set is forced
(`force_next_draw`) to the least-visited existing child before the action is
applied. Enumerated chance nodes and merged own-deck reservations are
unaffected; `stats()["chance_widenings"]` counts the forced reveals.

## 未出荷：購入済みカードを集合で持つ（2026-10-19）

- `PlayerState.purchased_cards` を購入順を持たない90ビットのカードIDの集合（`CardSet`、`src/card_set.h`）にした。
  `PlayerState` は152→80バイト、`Board` は592→448バイトになった。ルール・合法手・hashは変わらない。
- Python の `purchased_cards` はID昇順のlistを返す。代入は順不同を受け付け、範囲外のIDや重複は `ValueError`。
- snapshot の format・rules version は5のまま。購入済みカードはID昇順で書き出し、読み込みは並び順を問わない
  （購入順で書かれた過去の snapshot も読める）。同じ局面の snapshot のバイト列と、SPN の `bought:[…]` の並びは
  変わりうる。information state は元からID順なので変わらない。
- 準詰み探索の内部で使っていた `CardIdSet` は `CardSet` に統合した。
- 計測（300局面、同一マシン、学習の並走あり）: `clone_light` 約12.0ns→約9.6ns、複製＋`apply_trusted`
  約43.5ns→約38.6ns。

English: purchased cards are now an unordered 90-bit card-ID set. Python lists
them in ascending ID order, snapshots keep format/rules version 5 (written
ascending, read in any order), and Board shrinks from 592 to 448 bytes:
clone_light about 12.0 ns → 9.6 ns, clone + apply_trusted about 43.5 ns →
38.6 ns.

## 未出荷：局面の複製と手の適用の高速化（2026-10-18）

- `PlayerState` の購入履歴・取得貴族を固定長（90枚・12枚）にし、千日手の判定区間を8局面まで `Board` の中に持つ
  （`src/repetition_window.h`）。局面の複製は heap 確保を伴わなくなった。Python の `purchased_cards`・`acquired_nobles`
  に上限を超える長さを代入すると `ValueError` になる。
- 手の適用で千日手の局面キーを、トークンだけが動く決定のときだけ計算する。貴族の判定は資格のない手番で即座に終える。
- 計測（300局面、同一マシン）: `clone_light` 約28ns→約12ns、複製＋`apply_trusted` 約80ns→約41ns。ルール・合法手・
  hash・snapshot は変えていない。
- 使われなくなった性能カウンタ `purchased_card_vector_reallocations`・`acquired_noble_vector_reallocations` を削除した。

English: Board copies no longer allocate (fixed-capacity provenance lists and
an inline repetition window), and apply computes repetition keys only for
token decisions: clone_light about 28 ns → 12 ns, clone + apply_trusted about
80 ns → 41 ns. Rules and outputs are unchanged.

## 未出荷：場札予約の返却も補充を見てから選ぶ（行動空間V5）（2026-10-18）

- 場札の予約（`RESERVE_VISIBLE`）は返却を持たなくなった。予約（場札・山札）で11枚になったら返却フェーズ
  （`waiting_return`、`pending_decision=1`）に入り、同じプレイヤーが補充された場札・引いたカードを見てから
  `RETURN_GEM` で1枚返す。順序は「返却 → 貴族」。取得の返却は従来どおり同じActionに含む（`doc/engine_specs.md`）。
- 全行動policy用の行動空間を `ActionEncoderV5`（3049枠、`src/action_encoder_v5.h`）にした。場札予約は返却なしの
  12枠 `980 + level * 4 + slot`、購入は V3 id − 90。`ActionEncoderV4`（3121枠）と `v3_to_v4_id` /
  `v4_to_v3_id` / `v3_to_v4_table` は削除し、移行の手段は提供しない（`doc/action_space_v5.md`）。
  `v4_semantic_group_id` は `v5_semantic_group_id` に改名した（139群は同じ）。
- `V3SearchSession`、`near_mate_search` の `best_action_id`、`exact_mate_search` の `winning_root_action_id`、
  `root_mate_probe` の `action_id` は V5 ID になった。V2/V3 は返却フェーズを表現できず、返却付きの場札予約の枠は合法にならない。
- USI 1.3 / KIFU v1.2：正規形は `reserve:C10` → `return:U` の2手。旧来の1手表記 `reserve:C<id>/return:<C>` は
  入力に限り2手に展開する（`expand_usi_move`）。KIFU v1.0・v1.1 も読める。SPN は変えず、手番側の11枚は予約後の返却待ちとして読む。
- Game snapshot を format/rules version 5、情報集合を format 6 / rules 5 にした。version 1〜4 の snapshot は読めない
  （`Game.upgrade_snapshot_v1` は削除）。状態特徴量（196）と `pending_decision_features` の意味は変えない。
- 10枚での場札予約が補充ごとの返却判断になるため、詰み探索の節点数は増える（5手詰めのベンチ局面は約66万→150万）。
- `csplendor/api/usi_kifu.py` に残っていた、末尾の import で上書きされて使われない旧実装（USIの読み書き・棋譜の読み書き）を削除した。

English: Face-up reservations no longer carry a token return; any reservation
that reaches 11 tokens enters the return phase, and the return is chosen after
the refill is seen. `ActionEncoderV5` (3049 ids) replaces the deleted
`ActionEncoderV4`, with no migration helpers. USI 1.3 / KIFU v1.2 record the
return as a separate ply. Snapshots are version 5 only; information states are
format 6 / rules 5.

## 未出荷：準詰みの初手指定（2026-10-18）

- `near_mate_probability_cpp` に `required_root_action`（packed action code）を追加した。攻め側の初手をその手だけに
  限って準詰みの確率を評価する（`doc/mate_usage.md`）。dlsplendor の準詰みによる手の上書きが使う。

## 未出荷：V3 探索で観測者自身の山札予約を分岐させない選択肢（2026-10-17）

- `V3SearchConfig.merge_own_deck_reveal`（既定 `False`）を追加した。`True` では観測者の山札予約も chance 節点を作らず、
  その下の節点を共有する。相手の手の統計が「観測者が何を引いたか」を知る漏れが探索内で消える。chance 列挙はこの予約に
  効かず、この予約をまたぐ木の再利用はしない。root より前の伏せ札は既知の限界として `doc/mcts_v3.md` に書いた。

English: `merge_own_deck_reveal` keeps the observer's own deck reservation
inside the information set, so opponent nodes do not split by the drawn card.

## 未出荷：千日手を「同一局面4回目で引き分け」に改定（2026-10-14）

- 千日手の判定を、完全な局面（bank・場札・山札・貴族・両者のtoken／bonus／点数／予約／獲得貴族・手番・
  返却待ちなどの途中状態）が対局の中で4回目に現れたら引き分け（winner `-2`、`REPETITION`）に改めた。
  連続でなくてよい。旧規則（実質パスを両者3回ずつ連続）はこの規則に含まれ、同じ手で終局する。
  自己対局で、片方が組み合わせの違う返却を混ぜて旧判定をすり抜けた手詰まりの2局も千日手になる。
- `Board.passive_streak` を廃止し、判定区間 `Board.repetition_keys`（最後にカード・貴族・最終ラウンド・
  token総数が変わった後の局面の鍵）、`Board.repetition_count`、`Board.repetition_position_key()`、
  `Board.REPETITION_DRAW_COUNT`（4）を追加した。token総数は返却待ちを除いて減らないので、区間は厳密で、
  通常は空か短い。区間は厳密hash・観測hash（多重集合）・snapshot・情報集合に含み、探索の入力特徴量は変えない。
- MCTS・厳密な詰み探索・準詰み・ソルバーのoracle手は手の適用を共有するので、同じ規則で終局を判定する。
  10枚同士の交換が続く局面を区別するため、詰みのベンチ局面（5手詰め）のノード数は約62.5万から66万に増えた。
- Game snapshot を format/rules version 4、情報集合を format 5 / rules 4 にした。version 2・3 の snapshot は
  区間を空（その局面から開始）として読み込める。snapshot の上限を 64KiB に広げた。
- Web API の盤面の `passive_streak` を `repetition_count` に置き換えた。

English: A complete position occurring for the fourth time (not necessarily
consecutively) now draws by repetition, replacing the passive-streak rule.
`Board.passive_streak` is replaced by `Board.repetition_keys` /
`repetition_count`; snapshots are version 4 (2 and 3 still load) and
information states format 5 / rules 4.

## 未出荷：棋譜の結果に投了を追加（2026-10-11）

- 棋譜の結果に `Result: P<勝った側>_WIN RESIGN`（投了。投了したプレイヤーの相手の勝ち）を追加した（`doc/KIFU.md` §6）。
  盤面は終局しておらず、`FinalScores`・`TotalTurns` は投了の時点の値。読み書きは既存の detail と同じで、コードの変更はない。

## 未出荷：準詰みと厳密な詰みの深さ探索の C++ 化（2026-10-11）

- 準詰みの挟み込み（しきい値の問い合わせで深さごとに確率を挟む）を C++ の `near_mate_search`
  （`src/near_mate_probe.h`）にした。Python の `search_near_mate` はその薄いラッパーで、返す辞書の形式
  （`NEAR_MATE_FORMAT`）は変わらない。結果に最善手の V4 行動ID `best_action_id` を加えた。
- `search_reveal_verified_mate_depths(jobs=1)` の深さ探索を C++ の `exact_mate_search`
  （`src/exact_mate_search.h`）として公開した。`root_mate_probe` の終盤の厳密探索もこれを使う。
- どちらもシングルスレッドで Python に依存せず、WASM では `reveal_verified_solver.cpp` と
  `reveal_solver_components.cpp` だけでビルドできる。ノード上限の条件で旧実装と全項目一致をテストで確認した。

English: The near-mate bracketing (`near_mate_search`) and the jobs=1 exact
mate depth sweep (`exact_mate_search`) are now single-threaded C++ shared by
Python and WASM; `search_near_mate` keeps its dict format.

## 未出荷：千日手（2026-10-07）

- 両者が実質パス（`PASS`、または取ったのと同じ宝石を返す手 `Action.is_token_noop()`）を3回ずつ、
  連続6手番続けたら、千日手として引き分け（winner `-2`）で終局する。判定は手の適用の中で行うので、
  探索・詰みソルバー・Python・WASM が同じ終局を見る。先後を入れ替えた指し直しはしない。
- `Board.passive_streak`（連続回数）と `Board.end_reason`（`cs.GameEndReason`: `NONE` / `NORMAL` /
  `STALEMATE` / `REPETITION`）を追加した。回数は厳密hash・観測hash・snapshot・情報集合に含み、
  探索の入力特徴量（316次元）は変えない。
- Game snapshot を format/rules version 3、情報集合を format 4 / rules 3 にした。version 2 の snapshot は
  そのまま読める（回数0、終局済みなら `NORMAL`）。
- 棋譜の結果に `Result: DRAW STALEMATE`（両者パス）と `Result: DRAW REPETITION`（千日手）を追加した。
  Web API の盤面に `passive_streak`・`end_reason` を追加した。
- 詳細は `doc/engine_specs.md`「千日手」、`doc/KIFU.md` §6 を参照。

English: Six consecutive passive turns (three per player: PASS or a take
returning exactly the taken tokens) draw the game by repetition inside rule
application. New `Board.passive_streak` and `Board.end_reason`
(`GameEndReason`); snapshot v3 (v2 still loads), information state v4, KIFU
results `DRAW STALEMATE` / `DRAW REPETITION`. Search features are unchanged.

## 未出荷：root の詰みの探り（root_mate_probe、2026-10-05）

- AI が手を選ぶ前の root の詰み探索（発火条件、相手の非公開予約の除外、終盤予算、anytime の探り、
  終盤の厳密探索、合法手との照合）を C++ の `root_mate_probe`（`src/root_mate_probe.h`）にまとめ、
  `cs.root_mate_probe` / `cs.RootMateProbeConfig` / `cs.RootMateProbeResult` を追加した。
  スレッドと Python に依存しないので、WASM（embind）からも同じ結果で呼べる。
- ノード上限だけの条件では、dlsplendor の `RootMateSearch.probe`（新しい `MateSearchSession(jobs=1)`）と
  全項目が一致する。探りと厳密探索が1つの締め切りを共有するため、呼び出し全体が時間上限を超えない。
- 詳細は `doc/mate_usage.md` を参照。

English: New single-threaded `root_mate_probe` (C++, Python binding) reproducing
dlsplendor's RootMateSearch for both Python and WASM; one shared deadline
bounds the whole call.

## 未出荷：外部AI連携の削除（2026-10-05）

- Web APIの `POST /game/{session_id}/ai_move` と `GET /models`、`csplendor.api.ai_manager`・`ai_provider`・
  `external_ai_bridge`（`AIProvider`、`set_ai_provider()`、`CSPLENDOR_*_PATH` 環境変数）を削除した。
  AIは呼出し側で動かし、`action` / `action_usi` で着手する。PyTorchだけを入れる `[ml]` extraも削除した。
- 詰め問題集生成（`scripts/generate_mate_puzzles.py`）のGenbu/`dlsplendor` 対局を削除し、csplendorだけで動く
  `RandomPurchasePlayer`（購入手を優先する一様ランダム、`--seed` で再現可能）に置き換えた。`--genbu-*` 引数は廃止。
  進捗表示の段階名は `genbu_playout` から `playout` になった。
- csplendorは `dlsplendor` に依存しなくなった。

English: Removed the external-AI web endpoints (`/game/{id}/ai_move`, `/models`),
the `ai_manager`/`ai_provider`/`external_ai_bridge` modules and the `[ml]` extra.
Mate-puzzle generation no longer drives Genbu through `dlsplendor`; it plays
seeded random games that prefer purchases (`RandomPurchasePlayer`), and the
`--genbu-*` options are gone. csplendor no longer depends on `dlsplendor`.

## 未出荷：山札予約後の返却フェーズと行動空間V4（2026-10-05）

- 山札予約（`RESERVE_DECK`）は返却を持たなくなった。予約で11枚になると同じ手番のまま返却フェーズ
  （`Board.waiting_return`、`Board.pending_decision == 1`）に入り、めくれたカードを見てから
  `RETURN_GEM`（`ActionType` 7）で1枚返す。順序は「返却 → 貴族」。取得・公開予約の返却と購入は変更なし。
- `cs.ActionEncoderV4`（3121枠）を追加した。V3の山札予約21枠を3枠に畳み、`RETURN_GEM` 6枠を加えた。
  `v3_to_v4_table()` でV3のpolicyを移行できる。V2/V3は返却フェーズを表現できない（マスク空、`encode` は -1）。
  48枠の `ActionEncoderCpp` は返却フェーズ中だけslot 0..5を返却色に使う。
- `V3SearchSession` の行動IDをV4にした。`V3SearchConfig.pending_decision_features`（既定 True）で `waiting_return`・`waiting_noble` の2次元を末尾に足す（314→316次元）。
  `cs.v4_semantic_group_id` を追加した（139群）。
- Game snapshotをformat/rules version 2、情報集合をformat 3 / rules 2にした。version 1のsnapshotは
  拒否し、`Game.upgrade_snapshot_v1()` で一度だけ変換する。
- USIに `return:<C>` を追加した。山札予約の正規形は `reserve:L2` → `return:W` の2手。入力に限り旧表記
  `reserve:L2/return:W` を2手に展開する。棋譜の書き出しは `Splendor KIFU v1.1`（v1.0も読込可）。
  Web APIの盤面に `waiting_return`・`pending_decision` を追加した。
- 詰み探索では返却を予約手の一部として扱い、深さを消費しない。
- 詳細は `doc/action_space_v4.md` を参照。

English: Deck reservations no longer carry token returns; an 11-token
reservation enters a same-player return phase resolved by `RETURN_GEM` after
the drawn card is seen. New `ActionEncoderV4` (3121 ids) with a V3 migration
table; `V3SearchSession` now uses V4 ids and appends two pending-decision
features (waiting_return, waiting_noble) by default. Snapshot v2 (convert v1 with `Game.upgrade_snapshot_v1`),
information state v3, USI `return:<C>` and KIFU v1.1.

## 未出荷：ホットスポット高速化（2026-10-04）

- 探索結果・特徴量・行動IDを変えずに（mainとビット一致を確認）、エンジンのホットパスを高速化した。
  V3SearchSession は単一スレッドで main 比 1.31〜1.43 倍になった。
  内訳は、合法手の数え上げ、遅延MT19937、公開カード統計、V3コーデックの表引き、辺検索の改善である。
- `V3SearchConfig.num_threads`（既定1）を追加した。対局単位で collect/apply を並列化し、結果はスレッド数によらず同一である。
  64局ベンチでは、16スレッドで main（逐次）比 約8倍だった。
- `ActionEncoderV3.legal_action_ids(game)` を追加した。合法手のV3 IDを int32 配列で一括取得でき、Python で1手ずつ encode する場合の約20倍速い。
- スナップショット復元は約3.2倍、準詰みは約5%速くなった。
- 詳細・採用しなかった案・計測条件は `doc/speed_review_20261004.md` を参照。

English: Bit-identical hot-path optimizations (V3 search 1.31-1.43x single
threaded), an opt-in `V3SearchConfig.num_threads` for per-game parallel
collect/apply, and a batched `ActionEncoderV3.legal_action_ids`.

## 未出荷：最終高速化候補（2026-09-06）

- 計測・受入対象のエンジンは `b202e6a0cbb2eded9bc2ee5e59f750428e73ca49`。
  F1記録は `49878b661298bf45e39c5f5ca5afa6d0e363736a`。本体・buildは不変。
  F2/F3記録 `e486e27cbabdec4387f9d183a758720e1cf2caee` 後、承認された5テストのimportだけ是正した。
- 採用済みexact hash、noble mask、合法手生成、solver sidecar/TT圧縮、score/scratch、
  visible rollback/take代表化、返却順位選択、legacy record統合、owning NumPyを保持。
  mainの情報集合v2・frontierヒント修正はF1で統合済み。新しい高速化は追加しない。
- portable nativeのmain対厳密めくれ探索は独立再測定2.373倍。
  Python特徴量12.808倍、特徴量＋step6.044倍は別workload。倍率の乗算・AI全体への外挿はしない。
- LTO既定OFF。追加効果と並列MCTSの累積高速化は未確定。4A保留・棄却案・reference/VERIFY/fallbackを保持。
- 実モデルselfplay12/selfplay17のCPU受入、GUIワーカーの5/7手frontier通信を確認。
  ブラウザ/GPU/旧Genbu/実モデル速度A/Bは未実施。
- **READY_FOR_REVIEW**：候補追加テスト5ファイルのCI lint違反7件を最小修正。
  CI lint/security lint、関連73件、Python 3.12全体595件・coverage 58.89%が通過。
  元の失敗証跡を保持。
- F4前半：作業branch push・PR #26作成、隔離clean wheel受入PASS。
  hosted CIはClang constexpr上限、Python 3.8 driver、Windows slot testsで失敗し **BLOCKED**。
  原因・最小修正案のみ記録。本体・build・既存testの追加修正は未実施。
  main統合・push、常用環境更新、Release/PyPI公開は未実行、merge・導入は承認待ち。

English: This is an **unreleased** candidate. Retained optimizations and F1
cumulative measurements are unchanged. Real CPU consumer smoke checks passed,
and the seven test lint failures are now fixed with import-only changes. Local
checks passed (595 tests, coverage 58.89%). F4 clean-wheel acceptance passed, but
PR #26 CI exposed Clang/Python 3.8/Windows compatibility failures: BLOCKED.
Only the candidate branch was pushed; merge/deployment remain unapproved. Native LTO remains
opt-in and OFF by default; no whole-AI speedup or completed depth-7 proof-time
claim is made.

根拠 / Evidence:
[F1](doc/performance_experiments/final_main_vs_candidate_20260906.md)、
[F2/F3](doc/performance_experiments/f2_f3_shipping_review_20260906.md)、
[F3是正](doc/performance_experiments/f3_lint_correction_20260906.md)、
[F4前半](doc/performance_experiments/f4_premerge_review_20260906.md)、
[F4準備](doc/performance_experiments/f4_integration_runbook_20260906.md)。
