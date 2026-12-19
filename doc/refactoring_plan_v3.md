# csplendor 第3次リファクタリング計画（2026-12-18）

## 1. 経緯と方針

2026-12-18、オーナーの依頼で、`main`（2a83cc1）全体を 3 者が独立にレビューした（GPT-6.3 Astra、Gemini 4 Neon、Claude Fable 5.2）。そのうえで割れた点を議論し、代表（Claude Opus）が結論をまとめた。記録は `~/workspace/agents-hub/board/20261218-csplendor-full-review.md` にある。

- **結論**: 全面の書き直しはしない。置き換え済みの古いものを消し、正しさの不具合を直し、ビルドの構成を 1 つにする。
- **残す核**:
  - ルール（`board.h`・`game.h`・`move_generator.h`）
  - V5 の符号化
  - `mcts_v3.h`
  - DFS の詰み探索（`reveal_verified_solver.cpp`）と並列の詰み探索
  - 準詰み
  - visible_only solver（詰み問題集の生成に使う）
- **しないこと**:
  - `reveal_verified_solver.cpp` の全面分割
  - `src/` のフォルダ分け
  - `mcts_v3.h` の分割・改名
  - `csplendor.api.usi_*` の import 経路の移設

  理由は、ノード数まで固定された実装を崩す危険と、splendorgui の `engine/build.sh` がファイルを列挙している同時修正の費用。

第2次計画（[`refactoring_plan_v2.md`](refactoring_plan_v2.md)）は実施記録として残す。

## 2. 挙動の固定（段 0 の前提）

2 層で固定する。

1. **ビット一致層**（`tests/test_engine_golden.py`、正本は 2a83cc1 で採取。V3 探索の記録だけ段 2 で取り直した）
   - 合法手の符号・V5 の ID・両視点の 196 特徴のダイジェストと、両プレイヤーの 316 次元の入力（V3 探索の葉と同じ並び）の
     ダイジェスト（後者は段 1 の第三者チェックで足した。値は 2a83cc1 のビルドで採った）。
   - dlsplendor の既定とサイトの既定の設定での V3 探索。木の再利用を含め、root の訪問数・Q・root の値を記録する。
   - 詰み探索（`jobs=1`、ノード上限だけ、`max_memo_states` を明示）。判定・ノード数・主手順と、深さ掃引の結果を記録する。
   - 深さ掃引の返り値の全体（`tests/test_mate_depth_golden.py`、段 3 の前に ae88d07 で採取）。
     `search_reveal_verified_mate_depths` と `search_reveal_verified_mate_anytime` の返り値の辞書を、キーの順まで
     比べる。拒む引数の例外の文言も比べる。局面と引数は、詰み・反証・深さの範囲、ノード上限（深さの途中と、
     深さの境目ちょうど）、時間の上限（60 秒・+inf・NaN）、キャンセル、`required_root_action`（境界の値 -1・2^64−1・2^64 を
     含む）・優先手・順序表・no-take 探り（制限つきの探り）、証明 DAG（両形式と上限）、表の上限、`jobs`、深さの上限
     2^31−1、永続の不詰みの証明、終局済みの局面。
     時間に依存する値の扱い: `elapsed_ms` は、キーがあり 0 以上の float であることを確かめて比較から外す。時間の上限は、
     届かない大きさ（60 秒・+inf）か、作りからして満たされない NaN（厳密な掃引は最初の深さの前に止まり、anytime は
     上限なし）だけを記録する。途中で尽きる上限（50 ms・1 ns）は、止まる所が端末と時計の分解能によるので形だけを
     確かめる（第三者チェックの指摘。はじめは 1 ns を「最初の深さの前に尽きる」として記録していたが、時計の刻みが
     100 ns の Windows などでは経過が 0 と読めて最初の深さに入りうる）。`jobs=0` の解決値は端末によるので、
     `default_mate_jobs()` と一致することを確かめて置き換える。`jobs=2` は深さ 2 までは 1 スレッドなので全体を、
     深さ 3 以上は判定・キーの順・`jobs`・`last_completed_depth`・初手の有無を記録し、初手が合法なこととノード数が
     各深さの和であることを確かめる。
   - 削除とスイッチ整理の段では、この層が 1 つも変わらないことを門とする。
   - すべての項目を全 OS で比べる。V3 探索の記録は、はじめ Linux（libstdc++）だけで比べていた。
     `opponent_redeterminization` が山札を `std::shuffle` で混ぜ直し、その混ぜ方が標準ライブラリ（libstdc++・libc++・
     MSVC・サイトの Emscripten）ごとに違ったため（2026-12-18、段 0 の CI で判明）。段 2 で `portable_rng.h` の
     混ぜ方に替えて V3 探索の記録だけを取り直し、WASM でも同じ値になることを確かめた。
2. **判定層**（`tests/test_mate_brute_force.py`、常設）
   - 詰み探索の PROVEN を、通常の遷移（千日手・最終ラウンド・保留の決定を含む）による総当たりと突き合わせる。
   - golden は不具合も固定してしまうので、修正の正しさはこちらで確かめる。

不具合の修正でビット一致層が変わるときは、変わった項目と理由を commit に書き、golden を作り直す。

## 3. 段

| 段 | 範囲 | やめる基準 |
|---|---|---|
| 0 | 2 層のテストを足す。df-pn を消す（オーナー了承 2026-12-18）。レビューで再現した 6 件の不具合（§4）を TDD で直す | 総当たりと合わない判定が残る |
| 1 | 置き換え済みのものと、資料を整理する（下の箇条） | ビット一致層が変わる |
| 2 | 最適化スイッチを `-D` 付きの WASM で比べてから消し、ON 側だけ残す。V3 の山札の混ぜ直しを `std::shuffle` から OS によらない混ぜ方に替え（動きの変更として別 commit。golden を取り直す）、ビット一致層を全 OS と WASM で通す。splendorgui に WASM の再ビルドを頼む | 合わないスイッチだけ残す |
| 3 | 深さ掃引と健全性の検査を C++ に寄せる（`mate_depth.py` を薄くする） | 返り値が合わない |

段 1 の範囲（2026-12-18 実施。ビット一致層は変わらない。中身は `CHANGELOG.md` の同日の項）:

- 消すもの:
  - 旧 MCTS 一式（48 枠・196 特徴。共有木の並列・root 並列を含む）
  - V1/V2 の行動の符号化
  - `solve_reveal_verified_root_split_cpp`
  - FastAPI の Web API（オーナー了承 2026-12-18。どのサービスからも呼ばれていないことを確認済み）
- 公開契約と資料（`architecture.md` など）を今の実態（V5・3049 行動・316 次元・V3SearchSession）に合わせる。

段 2 の範囲（2026-12-19 実施）:

- **WASM での突き合わせ（消す前）**: サイトの WASM は `-D` を付けずにビルドするので、最適化スイッチがすべて OFF の側で
  動いていた。そこで、splendorgui の `engine/build.sh` と同じフラグで `csplendor.mjs`（`bindings_web.cpp` と
  `game_snapshot`・`information_state`・`reveal_verified_solver`・`reveal_solver_components`）を 2 通りにビルドした。
  `-D` なし（今のサイト）と、既定 ON の 17 個の `-D` 付き。両方を node で同じ仕事にかけ、出力を突き合わせた。
  - 合法手と状態: 40 局の全局面で、`legalActionsJson`・`legalActionIds`・両視点の `stateJson`・`spn`・終局の情報。
  - V3 探索: 11 局、248 手。`Search` の begin（木の再利用を含む）・collect・apply・`resultJson`。
    葉の入力のダイジェストと、root の訪問数・Q・値は float のビットで比べた。
  - 詰み探索: 16 局面 × 深さ 1〜3 × exact の有無で 96 回。判定・ノード数と統計・主手順・証明 DAG を比べた。
  - root の詰みの探り: 298 局面。時間の上限を外し、ノード数だけで止めた。
  - Q のビットと時間の上限なしの探りは、サイトの API では見えない（Q は 6 桁に丸め、探りは時間で止まる）。そのため、
    `bindings_web.cpp` をそのまま取り込む試験用の glue を足して読んだ。

  結果、693 件すべてが一致した。合わないスイッチはなかったので、すべて消す。同じ仕事を手元の Python 版（ON の側）でも
  流した。V3 探索は `opponent_redeterminization` が有効な局だけ食い違い、それ以外（合法手・詰み・探り・
  `opponent_redeterminization` が無効な V3 探索）はすべて一致した。食い違いの原因は `std::shuffle` の実装の違い
  （libstdc++ と libc++）で、下の混ぜ方の置き換えで直した。
  `CSPLENDOR_GROUP_TAKE_CANDIDATES` は visible_only solver だけのスイッチで、サイトには入っていない。
- **最適化スイッチを消し、ON の側だけを残す**（ビット一致層は変わらない）。対象は CMake の 17 個のスイッチと、
  ON・OFF のビルドで同じコードにするための実行時のフラグ（`*_enabled`）。
- **V3 の山札の混ぜ直しを OS によらない混ぜ方にする**（動きの変更）。`opponent_redeterminization` の混ぜ直しを
  `std::shuffle` から `portable_shuffle`（`portable_rng.h` の `PortableRng` による混ぜ方。`shuffled_clone_portable` と同じ
  もの。決定化の `shuffled_clone` は同じファイルの `LazyMt19937` と `portable_mt19937_shuffle` で、これも OS によらない）に替えた。
  混ぜ直しのたびに探索の乱数から 1 つ値を引き、それを種にする。golden は V3 探索の記録だけを取り直し、合法手・
  入力・詰み探索の記録は変わらない。上と同じ突き合わせで、WASM と Python 版の V3 探索が全 248 手で一致した。
- **診断用のビルドも消す**。対象は `CSPLENDOR_PERF_INSTRUMENTATION`（`perf_counters`）と
  `CSPLENDOR_VERIFY_INCREMENTAL_HASH`・`VERIFY_REVEAL_SEARCH_STATE`・`VERIFY_SOLVER_ROLLBACK`・
  `VERIFY_REVEAL_SCORE_ORDER`。理由は、CI・テストのどれも有効にしておらず、正しさは golden・総当たり・native test の
  oracle 比較で見ているから。`CSPLENDOR_VERIFY_DELTA_UNDO` は `tests/test_domain_undo_record.py` が使うので残す。
  第三者チェック（Astra・Neon、2026-12-19）の指摘で、消えた検査のうち次の 2 つを、診断用のビルドなしの native test に戻した。
  - 中断後の復元: `RevealVerifiedSolver::search_state_restored()`（solve ごとに 1 回、探索局面を root と、
    めくりの sidecar を走査の oracle と比べる）を足した。ノード上限と、決定的な途中キャンセル（テスト内の確保回数で
    token を立てる。時計は使わない）で止めた後に、呼び出し元の局面が変わらないこと、復元されていること、
    同じ solver で解き直すと新しい solver と同じ結果になることを確かめる。復元を壊すとテストが落ちることも確かめた。
  - `split_root` の辺の上限で frontier が完全かどうか。
- **Zobrist の塩を標準ライブラリによらなくする**（値は変わらない）。全範囲の `std::uniform_int_distribution<uint64_t>`
  の結果は実装定義なので、`std::mt19937_64` の出力をそのまま使う。libstdc++ はもともと同じ値を返していた
  （libstdc++ と Emscripten の libc++ で表全体のダイジェストが一致し、置き換えの前後でも一致した）。ハッシュは
  Python に `Board.hash()` として見え、詰み探索の移植の表（上限に達したときの上書き）でノード数にも効きうる。

段 3 の範囲（2026-12-19 実施。返り値と拒む引数は変わらない。変わる点は下の最後の項）:

- **先に返り値を固定する**: `tests/test_mate_depth_golden.py`（§2）を ae88d07 の Python の掃引で採ってから動かした。
- **深さのループと永続の不詰みの証明を C++ に寄せる**: もとは C++ の `exact_mate_search`（WASM と `root_mate_probe` 用）が
  Python の `search_reveal_verified_mate_depths` の写しで、同じループが 2 つあった。`exact_mate_search` を
  Python 版の全機能（`required_root_action`・優先手・証明 DAG・順序表・制限つきの探り・`line_transplant`・キャンセル・
  各深さの記録）に広げ、Python 版の anytime の掃引も `anytime_mate_search` として同じヘッダーに置いた。
  証明（`permanent_no_mate_certificate`）も C++ の 1 つにし、`MateSearchSession` もそれを使う。
- **`mate_depth.py` を薄くする**: 引数の検査、C++ の呼び出し、返り値への `format` と USI の文字列の追加だけ。
  返り値の辞書は C++ の binding が作る。
- `ExactMateSearchConfig` / `ExactMateSearchResult` の既存のメンバーは名前も変えない（splendorgui の
  `bindings_lab.cpp` が読む）。足したメンバーの既定は前の動きと同じ。
- 第三者チェック（Astra・Neon、2026-12-19）の指摘で直したもの: `required_root_action` の検査を Python に戻した
  （`2**64 - 1` が C++ の「指定なし」と同じ値になって検査をすり抜け、負の値と `2**64` 以上は pybind11 の変換で
  `TypeError` になっていた）。厳密な掃引の NaN の時間上限が上限なしになっていたのを、前と同じく最初の深さの前に
  止まるようにした。深さの計算を 64 ビットにした（`max_depth = 2**31 - 1` で `int` があふれた）。
- **変わる点**（返り値の辞書と拒む引数の文言は同じ。golden で確かめた）:
  - 時間の累計に、深さごとの Python の処理（辞書の生成・統計の和・次の呼び出し）が入らなくなった。同じ時間の上限でも、
    届く深さや止まる理由が前と違いうる（前より遅くはならない）。
  - GIL は深さごとではなく掃引の全体で 1 回だけ外す（局面の写しは最初の 1 回）。掃引の間はほかの Python のスレッドが
    ずっと動ける。別のスレッドからのキャンセルは前と同じく効く。
  - C++ の `exact_mate_search` を直接呼ぶとき（WASM・`root_mate_probe`）、表の上限の解決（空きメモリの読み取り）を
    時計の開始の前にした（Python 版と同じ）。`elapsed_ms` にその時間が入らない。判定は変わらない。
  - C++ の `exact_mate_search` を直接呼ぶときの NaN の時間上限は、上限なしから「最初の深さの前に止まる」になった
    （Python 版に合わせた）。0 以下は前と同じく上限なし。
  - `min_depth`・`max_depth` が 2^31−1 を超えると、呼び出しの時点で `TypeError` になる。前は、その深さの探索に
    来たとき（永続の不詰みの証明で止まるなら来ない）にだけ `TypeError` だった。

使う側への影響:

- 段 0〜2 では、dlsplendor・splendorgui のコードは変わらない。段 3 も変わらない（返り値が同じ。時間の累計の
  違いは上の「変わる点」）。
- 段 2 の後、サイトの WASM は初めて ON の側のコードで動く。結果は上の突き合わせで同じと確かめた。速さは変わりうる。
- 学習は `.so` を live import するので、差し替えは反復の境目で行う。

## 4. 段 0 で直す不具合

いずれも 2a83cc1 で再現済み。

1. **千日手**: 最終応手カット（`reveal_verified_solver.cpp` の `last_reply_cut_applies`）は、守り側が 4 回目の反復で引き分けにできる局面でも PROVEN を返す。
   - 区間に 3 回出た局面があるときは、このカットを使わない。
   - 置換表のキーは区間を多重集合で含むので、ほかの局面は変わらない。
2. **最終ラウンドの直接判定**: 根の `required_root_action` を無視する。根で手が指定されているときは、直接判定を使わない。
3. **最終ラウンドの証明 DAG**: 返却待ちを処理せずに中断する。判定本体と同じく、返却待ちと貴族待ちをたどる。
4. **V3 の空バッチ**: chance 列挙の結果がすべて終局のとき、評価行のない空のバッチを返す。探索が終わる前には空のバッチを返さず、そのまま次の探索に進む。
5. **V3 の root 訪問下限**:
   - 新しい木の初回評価も 1 回分を使うので、下限の合計は「予算 − 済んだ回数 − 1（新しい木のとき）」まで受け付ける。
   - 合法でない ID は例外にする。
6. **V3 の木の再利用**: 支払いモードと補充モードが違う局面には、木を再利用しない。
