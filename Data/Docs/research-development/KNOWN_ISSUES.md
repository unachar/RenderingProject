# 既知の問題

- RP-001: VirtualGeometryTraversalCSのランタイム試行で entry point 不在の記録あり。実害とフォールバックを調査中。
- RP-002: MegaLights起動ログに CoarseCull (cs_6_10 の intrinsic 解決) と RtxdiInitialTemporal (MLTargetWeight の引数数) の失敗記録あり。