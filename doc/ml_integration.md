# 機械学習・AI連携

[README](../README.md) / [ドキュメント索引](index.md)

## モデルの入力（316次元）

`V3SearchSession` の葉と `StateEncoder.encode_snapshots()` が返すモデルの入力は、次の4つをこの順に並べた316次元です。

| 部分 | 要素数 | 内容 |
|---|---:|---|
| 状態特徴量V1 | 196 | 下の表 |
| 公開カード統計 | 117 | `encode_public_card_statistics()`（レベルごとに39） |
| 物理席 | 1 | 先手 -1・後手 +1 |
| 保留中の判断 | 2 | `waiting_return`・`waiting_noble`（1.0 で保留中） |

## 状態特徴量V1（196要素）

`StateEncoder.encode_numpy(game, observer=...)` は `float32` のNumPy配列を返します。定義は [encoding_schema.h](../src/encoding_schema.h) と [state_encoder.h](../src/state_encoder.h) で定義しています。

| offset | 要素数 | 内容 | スケーリング |
|---:|---:|---|---|
| 0 | 6 | 銀行のトークン | 全色とも `/7` |
| 6 | 36 | player 0 | トークン6 `/10`、ボーナス5 `/10`、点数1 `/15`、予約3×8 |
| 42 | 36 | player 1 | 同上 |
| 78 | 96 | 公開カード12×8 | レベル順・スロット順 |
| 174 | 3 | 山札枚数 | 各レベル `/40` |
| 177 | 18 | 貴族3×6 | 点数 `/3`、要求5色 `/4` |
| 195 | 1 | 手番 | player ID `0` または `1` |

カード1枚の8要素は `[点数/5, コスト白/7, 青/7, 緑/7, 赤/7, 黒/7, bonus ID/5, level/3]` です。カードID自体は含みません。空きスロットはゼロ、相手の伏せ予約はレベルだけを残します。正規化はclippingではないため、点数などが1を超えることがあります。

```python
import csplendor as cs

game = cs.Game(seed=42)
observer = game.current_player
features = cs.StateEncoder.encode_numpy(game, observer=observer)
assert features.shape == (196,)
canonical = cs.StateEncoder.encode_canonical(game, player=observer, observer=observer)
assert len(canonical) == 196
```

`observer=-1`（既定）は完全情報です。対戦AIでは `0` / `1` を明示します。`encode_canonical()` の `player` は特徴量内のプレイヤー順、`observer` は情報公開範囲の指定であり、別の意味です。

V1に `waiting_noble`・`waiting_return`・`final_round` の独立した特徴はありません（`V3SearchSession` は `pending_decision_features` で `waiting_return`・`waiting_noble` の2次元を追加します。[V3探索](mcts_v3.md)）。新モデルに追加する場合は、既存196要素の意味を変えず別schemaとして定義してください。`StateEncoder.schema_version()`、`schema_fingerprint()`、`schema_sections()`、`gem_color_ids()` で既存契約を取得できます。

公開カード統計は `StateEncoder.encode_public_card_statistics(game, player, observer)` で単独でも取得できます。長さは `public_card_feature_size()`（117）です。

学習の replay buffer は、特徴量（V5 では 316 個の float32、1,264 B）の代わりに局面のスナップショット
（`Game.serialize_snapshot()`、約 200 B）を持てます。バッチを作るときに `StateEncoder.encode_snapshots(data, offsets, players,
public_card_features=True, physical_seat_feature=True, pending_decision_features=True)` で、行 i の局面
`data[offsets[i]:offsets[i+1]]` を手番 `players[i]` の視点（`player` と `observer` を同じにする）で符号化します。
並びは `V3SearchSession` の葉と同じで、196 個の基本特徴量、公開カード統計、物理席（先手 -1・後手 +1）、
保留中の判断（`waiting_return`・`waiting_noble`）の順です。結果は `(N, 次元)` の float32 配列で、変換中は GIL を
解放します。公開カード統計を持たずに物理席だけ、物理席を持たずに保留中の判断だけ、という組み合わせ・負の offsets・
範囲外の手番・壊れたスナップショットは `ValueError` です。

## 行動空間

| エンコーダ | サイズ | 意味 |
|---|---:|---|
| `ActionEncoderV5` | 3049 | 全行動policy用。予約の返却を分離し、`RETURN_GEM` 6枠を持つ |
| `ActionEncoderV3` | 3133 | V5の土台。購入をカードID、貴族を貴族IDで表現。返却フェーズは表現不可 |

全行動policyにはV5を利用します。予約（場札・山札）で11枚になると同じ手番のまま返却フェーズ（`board.waiting_return`）に入り、補充された場札・引いたカードを見てから返す色を選びます。この間の合法手は `RETURN_GEM` だけです。V3はこれを表現できず、返却フェーズのマスクは空、`encode` は `-1` です。詳細は [V5仕様](action_space_v5.md) / [V3仕様](action_space_v3.md)。旧V1（48枠）・V2（4869枠）・V4（3121枠）は削除し、移行手段は提供しません。`Game.legal_actions` の添字や `Action.pack()` の整数と、policyの行動IDは別物です。

```python
import numpy as np
import csplendor as cs

game = cs.Game(seed=42)
game.simple_payment_mode = False
mask = cs.ActionEncoderV5.get_action_mask(game)
action_id = int(np.flatnonzero(mask)[0])
action = cs.ActionEncoderV5.decode(action_id, game)
assert cs.ActionEncoderV5.encode(action, game) == action_id
assert game.apply(action)
```

policy の教師データや推論で合法手の ID 列が必要な場合は、`cs.ActionEncoderV5.legal_action_ids(game)`（V3 ID は `cs.ActionEncoderV3.legal_action_ids(game)`）を使えます（`game.legal_actions` と同じ順の int32 配列）。Python で1手ずつ `encode` するより約20倍速く、結果は同じです。

着手する局面のマスクでpolicyを制限します。終局時はV3/V5のマスクが全ゼロです。モデルには行動schemaのversion・fingerprintと支払いモードも保存してください。

## 探索との接続

木探索は `V3SearchSession`（[V3探索](mcts_v3.md)）だけで、行動IDはV5です。強制パスはV5のパス枠（3048）として合法手に含まれます。

非公開情報を扱う場合は観測者視点のdeterminizationを使い、実際の山札順や相手の伏せ予約を探索入力へ漏らさないでください。[情報集合の契約](information_state.md) も参照してください。
