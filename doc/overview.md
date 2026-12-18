# csplendor 概要

最終更新: 2026-12-18

`csplendor` は、2人用 Splendor のルール実行と木探索に向けたC++17エンジンである。
pybind11によるPython API、固定長action space、state feature、V3探索、詰み探索を提供する。

## 設計上の重点

- 高速性: 合法手生成、局面copy、action mask、探索の葉の符号化を最適化する。
- 互換性: 合法手順序、packed action、encoder、feature、snapshot、USI変換をversion付き契約で守る。
- 再現性: seed、portable RNG、固定corpus、golden testで差分を検証する。
- 境界: ルールエンジンは外部AI、学習処理、モデル、GUIを所有しない。
- 可搬性: portable buildを配布の既定とし、Apple Silicon native buildはローカル専用とする。

## 主な機能

- `Game`/`Board`/`PlayerState`による局面管理、apply/undo、versioned snapshot。
- allocation-free emitterによる合法手の列挙、count、packed code、index適用。
- 3049手のV5 action encoding（V3の3133手はその土台）。196要素のstate feature V1と、
  それを含む316次元のモデル入力。
- hidden informationのobserver-aware determinization。
- V5の行動IDの上の多対局探索`V3SearchSession`。
- visible-only/reveal-verified solver、並列の詰み探索、準詰み、詰み問題集のtooling。
- USI/SPN/KIFUのcodec（`csplendor.api`）。

## Repository構成

- `src/`: C++ domain、rules、encoding、V3探索、solver、binding。
- `csplendor/`: Python公開API、詰み探索の補助、USI/SPN/KIFU codec。
- `tests/`: Python契約/property/differential/performance testとnative subsystem test。
- `scripts/`: benchmark、再現、solver/puzzle CLI。
- `doc/`: 内部仕様、検証記録、計画。USI仕様は[USI.md](USI.md)。

Pythonは3.8以上、CMakeは3.13以上、C++17 compilerを前提とする。導入・性能値は
repository rootの`README.md`、依存方向は[`architecture.md`](architecture.md)、ゲーム契約は
[`engine_specs.md`](engine_specs.md)を参照する。
