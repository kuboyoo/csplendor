# リファクタリング互換性契約

この文書は、リファクタリング中に維持する API、状態、不変条件、所有権の
基準である。機械可読な分類は
[`refactoring_contracts.json`](refactoring_contracts.json) を正とし、CI で実装との
一致を検査する。分類は安定性を表すものであり、`experimental` も現在の
`csplendor.__all__` に含まれる公開名である。

## API の安定性

- `public`: 既存名、import path、引数、default、返却型、例外型を維持する。
- `experimental`: 公開は維持するが、文書化した移行期間を設ければ将来変更できる。
  現時点では `V3SearchSession`、詰み探索まわりの Python 名と、reveal-verified solver・
  根の詰みの見張り・準詰み・厳密な詰み探索の C++ header が該当する。
- `internal`: top-level Python API へ昇格させない。C++ header は同一リポジトリ内で
  利用できるが、外部互換性を保証しない。

`GemType`、`ActionType`、`Action::pack()`、V3/V5 action ID、196 feature（316 次元のモデル入力の先頭）、
snapshot version は分類によらず数値契約である。変更する場合は新しい version として追加し、
既存 version の意味を書き換えない。開発中のため旧 version は移行手順なしで削除してよい（例: V4 → V5、2026-12-18 の V1・V2 の削除）。

## 状態プロファイルと不変条件

| 条件 | reachable | editor | search | serialized |
|---|---|---|---|---|
| 配列長、ID範囲、固定容量 | 必須 | setter受理範囲で必須 | 必須 | deserialize時に必須 |
| bank/player間の宝石総数 | 必須 | 緩和可 | 入力状態を維持 | reachable由来なら必須 |
| visible/deck/reserve間のcard一意性 | 必須 | 緩和可 | determinization規則内で必須 | reachable由来なら必須 |
| `gems`/`bonuses` と packed値の同期 | 必須 | 公開setter後は必須 | 必須 | deserialize後は必須 |
| `reserved_count` と予約slot | 必須 | `reserved` setter後は同期 | 必須 | deserialize後は必須 |
| hash cacheがcanonical stateを反映 | 必須 | 公開setter後は必須 | 必須 | 復元直後は未計算でよい |
| undo history | 任意 | 任意 | `clone_light`では持たない | snapshot対象外 |
| hidden informationの実在性 | 必須 | 緩和可 | observerから整合する世界 | snapshot payloadどおり |
| 保留判断（`waiting_noble`と`waiting_return`は排他、`waiting_return`中の手番playerは11枚以上。`invalid_pending_decision`） | 必須 | 必須 | 必須 | deserialize時に必須 |
| 千日手（`repetition_keys`は空か2局面以上で現在局面で終わり、token総数が共通。`end_reason`は終局時だけ設定、`REPETITION`はdrawかつ現在局面が4回以上。`invalid_repetition_state`） | 必須 | 必須 | 必須 | deserialize時に必須 |

用語は次の意味で固定する。

- `reachable`: 正規の初期局面から公開された合法手だけで到達した局面。
- `editor`: Python setterや解析コードで組み立てた局面。局所的な形状・ID検査は通るが、
  ゲーム全体の資源保存やcard一意性までは保証しない。
- `search`: rollout、determinization、delta undo が一時所有する局面。外部に公開する前に
  search処理が自身の不変条件を回復する。
- `serialized`: versioned snapshotで表せる軽量状態。undo historyを含まない。

## フィールドの役割

| 区分 | 主なフィールド | 更新責任 |
|---|---|---|
| canonical | `Board.bank/visible/decks/nobles/players/turn/current_player/final_round/waiting_noble/waiting_return/winner`、playerのpoints・slot・count | `Game` transition、editor setter、snapshot restore |
| derived | `PlayerState.packed_gems`、`packed_bonuses`、`noble_eligibility_mask` | gems/bonuses更新と同時に同期 |
| provenance | `reserved_is_hidden`、Gameのaction/board history | reserve処理または履歴記録処理 |
| cache | `Board` のposition hash cache | canonical/provenance state変更時にinvalidate |

`purchased_count` は公開card配列から単純再計算する補助値ではなく、終局時の
tie-breakに使うcanonical fieldとして扱う。

内部APIの `csplendor::state::validate_invariants()` はこの表を実行可能な診断へ
落としたものである。局面やlazy hash cacheを変更せず、違反を安定したbit maskと
名称で返す。`reachable` / `search` では資源保存、一意性、provenanceまで検査し、
`editor` / `serialized` では局所構造、ID、derived値、cache整合性を検査する。

内部製品コードは、検証とpayload準備を完了したeditor更新では
`Board::begin_editor_mutation()`、合法手やrollback前提searchのhot pathでは
`Board::begin_unchecked_mutation()`を通してから状態を変更する。公開C++互換の
`invalidate_hash()`とpublic fieldは維持するが、内部経路ではnamed gatewayを正とする。

## 合法手・更新の契約

- 合法手の集合だけでなく生成順序も契約である。index適用、random値の剰余選択、
  encoderのfirst matchが順序を観測する。
- `MoveList` は最大2048手を保持する。editor状態で候補が上限を超える場合、例外では
  なく従来どおり生成順の先頭2048手を保持する。
- `Game.apply` は検査済みの公開入口、`apply_trusted` は既知の合法手向け入口である。
  trusted APIへ不正な手を渡した結果は互換性保証の対象外とする。
- `rule_transition.h` のsolver向け低レベル更新には、失敗までの部分更新を残して
  呼び出し側がrollbackする契約がある。リファクタリング中にtransactionalへ変えない。
- Python editor setterはpayload全体を検査してから書き込み、成功時にhashを
  invalidateする。失敗時に局面とcache状態を変更しない。
- `FixedStack::try_push_back()`はdata-dependentな容量失敗を返す内部API、
  `push_back_unchecked()`はcapacityを局所的に証明したhot path用APIである。従来の
  `push_back()`は公開C++互換のためoverflowを無視する挙動を維持する。

## copy、参照、メモリ所有権

- `Game::clone()`はaction/undo journalを含むfull copy、`clone_light()`と
  `shuffled_clone*()`は現在局面とmodeだけを所有するsearch copyである。
- versioned game snapshotは現在局面とmodeを永続化し、action/undo journalとlazy hash
  cacheを含めない。復元時のjournalは空、hashはinvalidから再計算する。
- production `undo()`は公開editorでapply後に変更された局面もaction前へ戻すため、完全
  `Board` snapshotを正とする。`UndoRecord`はdebug/differential検証用で本番履歴ではない。
- fieldごとのcanonical、derived、provenance、cache分類は
  `state_field_roles.h`で機械的に検査できる形で定義する。

- `Game.board` はGameが所有するboardへの参照であり、board setterは元のGameを更新する。
- `Board.players` と `Board.get_player()` はplayerのcopyを返す。変更は
  `Board.set_player()` で明示的に書き戻す。
- `Game.clone()` はundo historyを含む独立copy、`clone_light()` はhistoryを除いた
  独立copyである。
- encoder maskとV3探索が返すNumPy配列は返却後も有効なowning arrayである。
  shape、dtype、後続呼び出しからの独立性を維持する。
- GILを解放するsolverは、解放前に入力の `Game` を複製し、実行中に呼び出し元の変更を読まない。
- `V3SearchSession.apply` と `StateEncoder.encode_snapshots` は、渡されたNumPy配列を複製せずにGILを解放して読む
  （forcecastで型や並びを変換した場合だけ一時配列になる）。呼び出し元は、呼び出しが戻るまで別のスレッドから
  その配列を書き換えてはならない。

## 変更時の確認

公開名と分類は `tests/test_refactoring_contracts.py`、具体的な順序・hash・ownershipは
`tests/test_engine_baseline_contracts.py`、gem色とschema fingerprintは
`tests/test_gem_color_contract.py` が固定する。digestの変更が生じた場合はgolden値を
更新して通すのではなく、第2次計画の停止ゲートに従って仕様変更として分離する。

public C++ header一覧は`tests/CMakeLists.txt`のstandalone compile matrixと
`tests/test_public_header_matrix.py`でmanifestとの一致を確認する。C++ coverageはCI artifactとして
report-onlyで収集し、現時点では互換性gateの閾値に使わない。
