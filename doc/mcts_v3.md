# V3行動空間のネイティブ多対局探索（`V3SearchSession`）

[README](../README.md) / [ドキュメント索引](index.md)

`src/mcts_v3.h` は、`ActionEncoderV5`（3,049 ID。全支払い・全返却を別の枝として保持。
[V5仕様](action_space_v5.md)）の上で動く PUCT 探索です。名前は V3 のままですが、2026-10-18 から
`collect()` の合法手 ID、`apply()` の事前確率、`root_visits()` などが返す ID はすべて V5 ID です。
予約（場札・山札）後の返却フェーズでは `RETURN_GEM`（3042..3047）が合法手になります。csplendor の唯一の木探索で（旧 48 枠の MCTS は 2026-12-18 に削除）、
複数の対局を 1 つの session に登録して同時に進め、葉の評価要求を 1 つのバッチにまとめます。
学習用の自己対局・大量評価が目的で、探索の枝刈りやルール判断は増やしていません。

## 設計

- **多対局ロックステップ**: `collect()` は登録済みの全対局の木を降り、対局ごとに最大
  `leaf_batch_size` 個の新しい葉を集めて特徴量と合法手 ID を返します。`apply()` で
  事前確率と価値を入れ、逆伝播します。両関数の中で Python オブジェクトに触れないため、
  binding は GIL を解放します。`apply()` の `offsets` は 0 から始まり、行ごとに増え（どの行も合法手が1つ以上）、最後が `legal_ids` の長さで
  なければならず、違反は木に触れる前に `ValueError` になります。木の探索予算を使い切った（その回の `collect()`
  の中で終局・深さ打ち切りの逆伝播によって使い切った場合を含む）対局は、同じ `collect()` で rollout の行を返すため、
  空のバッチは「全対局に残りの評価がない」ことを意味します。めくれの列挙で全部のめくれが終局（または再利用した木で
  評価済み）だった節点はその場で完了し、評価の行を作らないので、`collect()` は予算が残る限り次の探索に進みます
  （2026-12-18 修正。以前は行のない探索を 1 行と数え、予算を残して空のバッチを返すことがあった）。
  空のバッチの `apply()` は何もしません。
- **決定化**: シミュレーションごとに root の観測者視点で `Game::shuffled_clone` を作り、
  その世界で木を降ります。木は観測者の情報集合木で、公開行動列で節点に到達します。
- **サンプル型 chance 節点**: 公開補充（場のカード購入・予約後の補充）と観測者自身の
  山札予約では、めくれたカード ID を key とする chance 節点を経由します。各シミュレーションは
  自分の世界でめくれた結果の枝を通るため、chance 節点の値は一様なめくれの経験平均になります。
  相手の山札予約は観測者に見えないので分岐せず、情報集合の中に留まります。
- **観測者自身の山札予約を分岐させない（任意、2026-10-17 追加）**: `merge_own_deck_reveal = true`（既定 `false`）では、
  観測者の山札予約も相手の山札予約と同じく chance 節点を作りません。引いたカードは各シミュレーションの世界の中にだけあり、
  その下の節点は観測者の手番も相手の手番も共有されます。既定の分岐では、予約の直後の相手の決定節点が引いたカードごとに
  別の節点になり、相手の手の統計が「観測者が何を引いたか」を知っている状態で育ちます（網の入力は手番側の視点で伏せ札を
  隠しているので、漏れは探索の統計だけです）。このフラグでその漏れは探索内のどの深さでも消えますが、代わりに探索内の
  観測者も自分が引いたカードを区別せずに先を読みます（共有節点の事前確率は最初に展開した世界のカードで決まり、
  他の世界でだけ合法な手は `unseen_action_prior` で足されます）。chance 列挙はこの予約には効かず（列挙は公開補充だけ）、
  手順に観測者の山札予約を含む木の再利用（`try_advance`）は行いません（共有節点の統計はカードを平均したもので、
  カードが分かった新しい root では使わない）。
- **root より前の伏せ札（既知の限界）**: root の時点で観測者が持っている伏せ札は、決定化で全世界に本物が固定されるため、
  相手の節点の統計は本物のカードを前提に育ちます。root の観測者の情報集合から世界を引く限り（多観測者 ISMCTS でも）
  避けられません。
- **列挙型 chance 節点（任意、2026-09-30 追加）**: `chance_enumeration_depth = D`（既定 0）で、
  root から D 手以内の chance 節点は初回到達時にその段の観測者未見カード
  （`Board::observable_card_pool`: 山札＋相手の非公開予約）を 1 枚ずつ次のめくれに固定した
  子局面をすべて作り、1 バッチで評価します（予算は 1 シミュレーション分）。chance 節点は
  子の値の平均（`chance_risk_weight` で行動側にとって最悪の値を混合）から始まります。
  終局する子は評価せず勝敗を使います。以後のシミュレーションは従来どおり世界のめくれに従います。
  `chance_control_variate = true` では、その後の逆伝播で chance 節点とその上の節点に
  v − v0(めくれ) + mean(v0) を渡し、めくれの抽選による分散を除きます（下の部分木には v のまま）。
  `stats()` の `chance_enumerations` / `chance_rows` で回数と評価行数を確認できます。
- **サンプル型 chance 節点の漸進的拡幅（任意、2026-10-20 追加）**: `chance_widening_base = C`、
  `chance_widening_alpha = α`（既定はどちらも 0）。両方が正のとき、サンプル型 chance 節点が持てる結果（めくれたカード）の
  子の数を k(n) = ceil(C · n^α)（n はその chance 節点の訪問数。評価待ちの仮訪問を含む）に抑えます。
  世界がめくる次のカード（その段の山札の先頭）が既存の子でなく、子の数がすでに k(n) 以上なら、行動を適用する前に
  `force_next_draw` で既存の子のうち訪問数（仮訪問を含む）が最少のカード（同数なら ID 最小）を山札の先頭に置き、
  シミュレーションはその子を通ります。その世界で置けないカード（その世界では既に場や購入済みにある）は次に訪問数の少ない子を
  試し、どれも置けなければ世界のめくれに従います（子が k(n) を超えることがある）。
  訪問数は従来どおり子ごとに数え、chance 節点の値も従来どおり経路を通った評価の平均です。
  どちらかが 0 なら無効で、探索の出力は拡幅のない実装とビット単位で同じです（負の値は `V3SearchSession` の構築で
  `ValueError`）。列挙済み（`enumerated`）の chance 節点は全結果を子に持つので対象外で、`chance_enumeration_depth` と
  併用すると root 近くは列挙、それより深い節点は拡幅になります。`merge_own_deck_reveal = true` で chance 節点を作らない
  観測者の山札予約には効きません（分岐しないものは拡幅もしない）。木の再利用（`try_advance`）は実際のめくれが子に
  ないと木を捨てるので、拡幅中は再利用に失敗する手が増えます。`stats()` の `chance_widenings` で強制した回数を確認できます。
- **手をまたぐ木の再利用とメモリ（2026-10-31 更新）**: `advance_game(slot, game, actions, observer, seed, ...)` は、
  前回の root から実際に指された公開行動列 `actions`（両者の手）をたどり、行き着いた展開済みの決定節点を新しい root に
  します（`GameSearch::try_advance`）。めくれは実際の遷移（場の補充、観測者自身の山札予約）から求め、相手の伏せ情報は
  使いません。たどれない（未展開・めくれが子にない・観測ハッシュが違う・観測者が違う・支払いモードか補充モードが違う・
  評価待ちの葉がある）ときは
  `reset_game` と同じく新しい木で始めます。引き継いだ訪問は統計に残り、`budget_` は新規の探索回数で `completed_` を
  0 に戻すので、再利用は 1 手の評価回数を減らさず、引き継いだ訪問の分だけ木が大きく（読みが深く）なります。
  再利用に成功すると、新しい root から辿れる節点だけを新しい配列に幅優先順（root が 0）で詰め直し、`Edge::child` の
  添字を付け替えて古い配列を解放します。選ばれなかった手や相手が選ばなかった手の部分木はここで手放すので、
  1 局の間に節点が増え続けることはなく、`node_count()` は新しい root の部分木の大きさになります。詰め直しは添字の
  振り直しだけで、節点の統計（訪問数・価値・事前確率・列挙値）と乱数の消費は変えないため、続きの探索は詰め直さない
  場合とビット単位で同じです。節点の添字を持つのは `root_index_` と評価待ちの葉（`PendingLeaf` の `node`/`path`/`chance`、
  chance 列挙の待ち `chance_pending_`）で、評価待ちがある間は `try_advance` しないため、詰め直しの時点で付け替えが
  必要なのは `root_index_` と `Edge::child` だけです（root の訪問下限 `floors_` は行動 ID を持ち、再利用時に消します）。
- **探索回数の延長（2026-12-17 追加）**: `extend_budget(slot, num_simulations)` は、そのスロットの上限を「始めてからの
  合計」で `num_simulations` に上げます。木・乱数の状態・訪問数・`simulations(slot)` はそのまま続くので、800 → 1,600 → …
  と 1 本の木を読み進め、各段でちょうど止めて結果を読めます。終局の葉は `collect()` の中でその場で数えられるため、
  上限を大きく取って外側で止める方法では、1 手詰めのような局面で目標を大きく超えます。今の上限より小さい指定は
  `ValueError`、そのスロットに評価待ちの葉がある間と、ロールアウトが始まった後（`rollout_samples > 0` では木が終わる
  のと同じ `collect()` で始まる）は `RuntimeError` です。各段の終わりでバッチが上限で切れるので、延ばした探索は
  最初から大きい上限で始めた探索と（`leaf_batch_size = 1` を除き）同じ結果になるとは限りません。
- **root の訪問下限**: `set_root_visit_floor(slot, actions, visits)` は、各手に今の訪問数へ足して `visits` 回の訪問を
  先に割り当てます。前の下限は置き換えます。合計が空いている探索回数（上限 − 済んだ回数 − 評価待ちの葉。root が
  まだ評価されていない新しい木では、root の評価に 1 回使うのでさらに 1 を引く）を超えるとき、root で合法でない行動 ID を含むときは
  `ValueError` で、前の下限が残ります。延長の後に付け直せます（2026-12-18、root の評価分と合法性の検査を追加）。
- **辺の大きさ（2026-11-07 更新）**: 木のメモリの約 9 割は辺（`Edge`）の配列です。辺は 16 バイトで、行動 ID または
  めくれたカード ID（`key`）、子の添字（`child`）、事前確率（`prior`）と、節点の種類で意味が決まる 4 バイトを持ちます。
  4 バイトは、決定節点の辺ではノイズ前の事前確率（`clean_prior`）、chance 節点の辺では列挙しためくれの値
  （`chance_value`）です。片方の種類の節点はもう片方を使わないので、同じ場所に重ねても値は変わらず、探索結果と
  `root_clean_priors()` は重ねる前とビット単位で同じです。
- **二段階選択（任意）**: `semantic_groups=true` で「支払い・返却を畳んだ主判断」（139 群）で
  PUCT を行い、選んだ群の中でもう一度 PUCT を行います。既定は平坦な PUCT です。
- **virtual loss**: 1 バッチ内の葉が重ならないように、収集中の経路に仮訪問を加えます。
  評価待ちの節点を再び選んだ場合、その対局はそのラウンドの収集を終えます。
- **未展開時に見えなかった合法手**: 世界によって合法手集合が異なる場合、展開時に事前確率を
  持たなかった手には `unseen_action_prior`（既定 1e-3）を与えます。
- **終局・深さ上限**: 終局は勝敗（±1、引き分け 0）、`max_depth` 到達は `draw_value` で逆伝播します。
  強制パスは PASS（3048）を唯一の合法手として扱います。
- **対局単位のマルチスレッド（任意、2026-10-04 追加）**: `num_threads`（既定 1）を 2 以上にすると、
  `collect()` / `apply()` が対局ごとに独立したスレッドで処理されます。各対局は自分の木・乱数・作業領域だけを
  使い、葉は slot 順に連結され、`apply()` も対局ごとに行の順序を保ちます。そのため、バッチの並び・乱数列・
  木の更新はスレッド数によらず同一です。`num_threads=1` は従来の逐次処理と同じ経路です。
  1 プロセスで多数の対局を探索する場合に有効です。複数プロセスで並列実行している場合は、プロセス数と合わせて
  CPU コア数を超えないようにしてください。

シミュレーション途中で手番が替わるたびに、両者に見えない山札の並びを混ぜ直す（相手手番での再決定化）には
`opponent_redeterminization=True` を指定します（既定は `False`、dlsplendor とサイトは `True`）。
混ぜ方は `portable_rng.h` の `portable_shuffle` で、種は探索の乱数から引きます。標準ライブラリによらないので、
同じ種なら Linux・macOS・Windows・WASM で同じ探索になります（root の Dirichlet ノイズは `std::gamma_distribution`
を使うので、ノイズを入れた探索は標準ライブラリによって変わります）。

含まれないもの: 詰み探索、反復回避。これらは呼び出し側（dlsplendor）で必要に応じて重ねます。

## 入力特徴量

葉の特徴量は `StateEncoder::encode_canonical(world, player, observer=player)`（196）に、
`public_card_features` で `encode_public_card_statistics`（117）、`physical_seat_feature` で
座席符号（先手 −1／後手 +1）、`pending_decision_features`（既定 `True`）で手番内の保留判断2次元
（index 314 = `waiting_return`、index 315 = `waiting_noble`。立っていれば 1.0、それ以外 0.0）を
この順に連結したもので、既定は 316 次元です。返却と貴族選択は同じプレイヤーが続けて指す2段目の判断で、
価値網が「まだ自分の手番が残っている」局面を区別できるようにします。
保留判断の2次元を除く 314 次元にする場合は `pending_decision_features = False` にします。次元は `config.state_dim` で確認できます。

## Python API

```python
import csplendor as cs
config = cs.V3SearchConfig()
config.num_simulations = 800
config.leaf_batch_size = 32
config.num_threads = 4              # 任意。既定 1（結果はスレッド数によらず同一）
session = cs.V3SearchSession(config)
slot = session.add_game(game, observer=game.current_player, seed=1, root_noise=False)
while not session.all_done():
    features, legal_ids, offsets, slots = session.collect()   # features: (N, 316)、legal_ids は V5 ID
    if len(slots) == 0:
        break
    priors, values = evaluate(features, legal_ids, offsets)    # priors は legal_ids と同じ並び
    session.apply(legal_ids, offsets, priors, values)
visits = session.root_visits(slot)          # {action_id: visits}
q = session.root_action_values(slot)        # {action_id: root 視点の Q}
session.extend_budget(slot, 1600)           # 同じ木を合計 1,600 回まで続ける（この後また collect/apply を回す）
session.reset_game(slot, next_game, observer, seed)
# 木の再利用: 前回の root から指された V5 ID の列を渡す。失敗時は reset_game と同じ。
reused = session.advance_game(slot, next_game, played_since_root, observer, seed)
nodes = session.node_count(slot)            # 再利用後は新しい root の部分木の節点数
```

`v5_semantic_group_id(action_id)` は V5 ID の主判断の群番号（139 群）を返し、探索の二段階選択はこれを使います。
0..132 は V3 と同じ配置（PASS は 132）で、`RETURN_GEM` は 133..138（白・青・緑・赤・黒・金）です。
`v3_semantic_group_id(action_id)` は V3 ID 用（133 群）で、意味は変わりません。

## 検証

`tests/test_mcts_v3.py`: 予算どおりの訪問数、root の訪問手が合法手集合に含まれること、
同一 seed の再現性、バッチ形状、価値の符号（深さ 1 のみの構成で厳密検証）、root ノイズ、
二段階選択、不正な観測者の拒否、`num_threads` を変えても同じ探索結果になること、
木の再利用で詰め直したあとの root 統計・続きの探索が詰め直す前の実装（a00c5f2）の記録とビット一致すること
（`tests/data/v3_reuse_golden_a00c5f2.json`）。
上限の延長が各段でちょうど止まり（すべての手が終局する局面を含む）、葉のバッチ 1 では最初から大きい上限で始めた探索と
ビット一致すること。
`tests/v3_reuse_compact_unit.cpp`: 再利用後の `node_count()` が新しい root から辿れる節点数に一致して旧木より小さいこと、
詰め直した部分木が旧木の同じ部分木と（添字以外）同一であること。
`tests/v3_session_parallel_unit.cpp`: スレッド数 1/2/4/16 で全バッチと木がビット一致すること
（rollout・chance 列挙を含む構成も対象。ThreadSanitizer でも実行）。

速度の目安（dlsplendor 側の計測、Ryzen 9 7900X＋RTX 4060 Ti、selfplay21 の 3.4M パラメータ網、
800 探索、64 局同時、1 Python thread）: 約 5,400 局/時、約 6.5 万 sim/秒。
Python 実装の木探索は 12 プロセスで約 420 局/時でした。詳細は dlsplendor 側の
`doc/native_v3_search_20260929.md` を参照してください。

上の値は 2026-10-04 の高速化より前の計測です。この高速化では、NN 推論を除いたエンジン部分が
1 スレッドで 1.31〜1.43 倍になりました（結果はビット一致）。さらに `num_threads=16` では、従来の逐次処理の
約 8 倍になります。条件は [速度ベンチマーク](performance_benchmarks.md) を参照してください。
