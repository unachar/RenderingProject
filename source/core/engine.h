#pragma once

class Engine
{
  public:
    static void Init();
    static void Uninit();
    // 対話的な終了用：保存が必要なものだけを書き出し、GPU の完了を待つ。
    // この後は資源を解放せずにプロセスを終了する（OS が回収する）。
    // バックグラウンドの計算（VG / メッシュレットの構築、雲のノイズ、サムネイル、シェーダーのコンパイル、
    // プロシージャル生成など）の完了は待たない。
    static void PrepareForFastExit();
    static void Run();

  private:
    static void Update();
    static void Draw();
};
