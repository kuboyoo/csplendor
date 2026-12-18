# csplendor ドキュメント索引

最初に [README](../README.md) の必要環境・セットアップ・サンプルコードを参照してください。以下は利用目的別の詳細資料です。

## エンジン・データ仕様

| 資料 | 内容 |
|---|---|
| [エンジン仕様](engine_specs.md) | 2人用ルール、局面、手番、支払いモード |
| [カード・貴族カタログ](card_catalog.md) | カード90枚・貴族12種類のID、色、得点、コスト |
| [Python API](api_ref.md) | Game、Board、Action、静的データ |
| [snapshot](game_snapshot.md) | 完全情報を含む版付き局面保存 |
| [情報集合の識別](information_state.md) | 観測者別の局面キー・定石DB |
| [macOSビルド](building.md) | Apple Silicon、portable/native、wheel |

## AIを開発する

| 資料 | 内容 |
|---|---|
| [機械学習連携](ml_integration.md) | 316次元の入力（196特徴＋公開カード統計など）、observer、V5行動マスク、schema |
| [AI向け仕様](ai_engine_spec.md) | 貴族選択・終局phase・Actionフィールド |
| [行動空間V5](action_space_v5.md) / [V3](action_space_v3.md) | 3049 / 3133枠の意味とエンコード。V5は予約後の返却（`RETURN_GEM`）を別の行動として持つ。V3はV5の土台 |
| [詰み探索ガイド](mate_usage.md) | API、CLI、DAG、問題集生成 |
| [ソルバー仕様](SOLVER.md) | 深さ・証明・Unknown・予算の契約 |
| [V3多対局探索](mcts_v3.md) | 唯一の木探索。V5の3,049行動上のPUCT。多対局の葉バッチ、決定化、サンプル型chance、対局単位のマルチスレッド |
| [速度ベンチマーク](performance_benchmarks.md) | 測定値、条件、対象commit、再現手順 |
| [CIでの性能の検査](performance_ci.md) | ピークメモリの上限と、命令数の新旧比較（cachegrind） |

## 対戦サービス・外部AIを接続する

| 資料 | 内容 |
|---|---|
| [READMEのサービス連携](../README.md#対戦サービスへの組み込み) | 正規局面、秘匿情報、時間・排他・永続化の分担 |
| [USIプロトコル仕様](USI.md)（[English](USI.en.md)） | Universal Splendor Protocol。コマンド、SPN、着手記法の仕様 |
| [棋譜](KIFU.md) | 棋譜の保存・再生形式 |

## エンジン内部開発

- [アーキテクチャ](architecture.md): C++/Pythonの依存関係と責務。
- [互換契約](refactoring_contracts.md): API分類、状態不変条件、所有権。
- [技術概要](overview.md): コアの構造。

## 過去の検証・設計記録

以下は当時の対象commit・環境・判断を記録した資料です。現在の導入手順や最新HEADの測定値はREADMEとベンチマーク資料から確認してください。記録中の「承認待ち」「未完了」などは、その記録時点の状態です。

- [リリース検証](release_validation.md)
- [第3次リファクタリング計画（2026-12-18）](refactoring_plan_v3.md) / [第2次計画・完了記録](refactoring_plan_v2.md) / [フェーズ別記録](refactoring_plan/README.md)
- [ホットスポット高速化のレビューと実施結果（2026-10-04）](speed_review_20261004.md)
- [性能実験の記録ディレクトリ](performance_experiments/)
- [先読みの並列化の設計（2026-11-08）](parallel_search_design.md): 詰み探索の 2 段タスク列＋共有置換表と、`V3SearchSession` の並列化の設計
