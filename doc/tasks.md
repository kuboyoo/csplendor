# csplendor 継続課題

最終更新: 2026-12-18

第1次リファクタリング（Phase 0--7）と第2次リファクタリング（R0--R8）は完了した。
完了内容は[`refactoring_plan/README.md`](refactoring_plan/README.md)と
[`refactoring_plan_v2.md`](refactoring_plan_v2.md)に残し、第3次は[`refactoring_plan_v3.md`](refactoring_plan_v3.md)で進める。この文書では未完了の独立課題だけを扱う。

## 性能候補

次の変更はprofileで支配項を確認してから独立A/Bとして行う。

- platform別SIMD affordabilityの試作とportable scalar実装との比較。
- bank/inventory maskの追加がbranch/cache missを実際に減らすかの検証。
- `Action`の内部compact表現。公開layout/packed codeは維持する。
- solver別のnodes/s、peak RSS、proof変換costの継続計測。

## Domainと互換性

- 公開C++ fieldを将来private化する場合の互換shimとmajor-version移行。
- production undoをdelta化するかは、full snapshotより優位な実workloadが確認できた場合だけ再評価する。
- encoder/feature/snapshot/traceの新version追加時に旧version readerと移行期間を定義する。

## Release運用

- C++ coverageはreport-onlyを継続し、複数回の分布と未被覆領域を確認後に閾値を提案する。
- PyPI公開前にmanylinux repair、TestPyPI、配布wheelのmacOS/Windows隔離installを行う。
- setuptoolsの2027年非互換化より前にlicense metadataをSPDX文字列へ移行する。
- `usi`仕様や`dlsplendor` consumer変更時はcross-repository compatibility testを同時に更新する。

完了済み項目をこの一覧へ戻さず、仕様変更・性能改善・release作業はそれぞれ独立PRとして扱う。
