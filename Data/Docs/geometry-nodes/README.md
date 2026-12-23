# ジオメトリノード

ノードで形状・配置・属性を作る仕組みと、それに合わせて作り直したエディターの文書。

![サンプル 6 種](images/samples.jpg)

| 文書 | 内容 |
|---|---|
| [user-manual.md](user-manual.md) | 使い方。最初の 5 分、操作一覧、困ったとき |
| [node-reference.md](node-reference.md) | 全ノードの説明（実装から自動生成） |
| [architecture.md](architecture.md) | 設計。データの流れ、評価、GPU、エンジンとの接続 |
| [benchmarks.md](benchmarks.md) | 計測値。変更前後の比較と条件 |
| [ui-redesign.md](ui-redesign.md) | エディターの作り直し。変更前後 |
| [audit.md](audit.md) | 作業前に調べた既存機能の状態 |
| [references.md](references.md) | 参考資料。URL・使った理由・反映した場所・ライセンス |
| [progress.md](progress.md) | 進み具合、**未確認の項目**、既知の問題、次にすること |

サンプルは `asset/geometry/*.geograph`。どれも汎用ノードだけで組んであり、専用の処理は無い。
