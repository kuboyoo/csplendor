# csplendor アーキテクチャ

最終更新: 2026-12-19

`csplendor` は2人用 Splendor の状態、合法手、局面更新、探索、C++/Python
bindingを管理する。GUI、学習実験、モデル、収集データは対象外である。USIの仕様は
[doc/USI.md](USI.md) に置く。

## レイヤーと依存方向

```text
Python利用者（dlsplendor、splendorgui など）
        |
        v
Python package helpers（詰み探索の深さ掃引の包み・MateSearchSession、USI/SPN/KIFU codec）
        |
        v
pybind11 subsystem registrations
        |
        +--> V3探索（V3SearchSession） / solver facades
        |          |
        |          v
        +--> encoding schema / encoders（V3・V5、state feature）
        |          |
        |          v
        +--> rule query / transition / move generation
                   |
                   v
             domain state
```

下位層は上位のPython helperや外部AIへ依存しない。探索とsolverは
公開された`Game`/`Board`、合法手、packed action、hashを共有境界とし、互いの探索内部へ
依存しない。

## C++コア

- domain: `types.h`、`action.h`、`player.h`、`board.h`、`game.h`。`Game`が現在局面、
  mode、action/undo journalを所有する公開facadeである。
- rules: `rule_query.h`を副作用のない照会、`rule_transition.h`を内部更新、
  `move_generator.h`をallocation-freeな合法手列挙の唯一の実装とする。
- state safety: `state_invariants.*`がreachable/editor/search/serializedの4 profileを診断し、
  editor更新とtrusted hot pathは別のmutation gatewayを通る。
- encoding: `encoding_schema.h`がaction V3/V5とstate feature V1のversion、size、offset、
  色順序を定義する。V5（3049行動）が全行動policyの符号、V3（3133行動）はV5の土台である。
  `StateEncoder`の196特徴に公開カード統計・物理席・保留中の判断を足した316次元が
  V3探索の葉とモデルの入力になる。
- search: `mcts_v3.h`の`V3SearchSession`が唯一の木探索である。V5の行動IDの上で
  複数の対局の葉を1つのバッチにまとめ、対局単位でマルチスレッド化する。
- solver: visible-onlyとreveal-verifiedのfacadeはPImplを使い、共通value type、hidden outcome、
  proof DAG storageをcompiled coreへ分離する。並列の詰み探索は`parallel_mate_solver.h`、
  準詰みは`near_mate_probe.h`、根の詰みの見張りは`root_mate_probe.h`、深さ掃引（厳密と anytime、
  永続の不詰みの証明）は`exact_mate_search.h`にある。

CMakeでは公開include/CPU設定を`csplendor_core_config`、非template実装を
`csplendor_core`に置く。Python module初期化は薄い`bindings.cpp`からdomain、rules、
encoding、solver、V3探索別の登録翻訳単位を呼ぶ。公開C++ headerの分類は
[`refactoring_contracts.json`](refactoring_contracts.json)で定義し、public headerは
それぞれ単独includeでCI compileする。

## Python package

`csplendor`は`_csplendor`の公開名と、詰み探索の補助（`mate_depth.py`、`mate_session.py`、
`mate_frontier.py`、`near_mate.py`）を公開する。

`csplendor.api`はUSI/SPN/KIFUのcodecだけを置く。token/parser/DTO、legal-action resolver、
serializer/codecに分かれ、仕様は[doc/USI.md](USI.md)に置く。HTTPのサーバーは持たない。

## 状態・互換性

- 宝石IDは`Diamond, Sapphire, Emerald, Ruby, Onyx, Gold = 0..5`で固定する。
- 合法手は集合だけでなく順序と2048件超過時のprefixも互換契約とする。
- `clone()`はjournalを含むfull copy、`clone_light()`/`shuffled_clone*()`は現在局面だけの
  search copy、snapshotはversioned current stateである。
- 公開API、action ID、feature layout、snapshot、proof digestを変える場合は
  リファクタリングと分離し、新versionを用意する。開発中のため旧versionは移行手順なしで消してよい。

詳細は[`refactoring_contracts.md`](refactoring_contracts.md)を参照する。

## 検証境界

Python 3.8--3.12、native CTest、GCC/Clang strict warning、ASan/UBSan、TSan、package/wheel、
macOS arm64、Ubuntu arm64、Windows x64をCIで確認する。Python coverageは50% gate、
C++ coverageは現時点ではreport-onlyである。挙動は`tests/test_engine_golden.py`（ビット一致）と
`tests/test_mate_brute_force.py`（判定の総当たり）で固定する。性能は固定hostの同一workload A/Bで評価し、
絶対値だけをmerge gateにはしない。
