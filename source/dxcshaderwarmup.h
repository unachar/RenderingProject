#pragma once

#include <windows.h>
#include <d3dcommon.h>

#include <cstdint>
#include <string>
#include <vector>

// 起動時シェーダーの先行コンパイル（UE の PSO / シェーダーパイプラインキャッシュや Unity の
// シェーダーバリアントのウォームアップと同じ考え方）。
//
// 1. 起動中に DXC へ渡したコンパイル要求（引数一式）を記録し、Data/Cache/Shaders のマニフェストに保存する。
// 2. 次回の起動直後から、マニフェストの要求をワーカースレッドで並列にコンパイルする。
// 3. メインスレッドが同じ要求を出したら、ワーカーの結果を受け取る（実行中なら完了を待つ）。
//
// シェーダーやインクルードを書き換えた直後の起動（キャッシュが効かない起動）で、重いシェーダーの
// コンパイルがメインスレッドで 1 本ずつ直列に走るのを避けるのが目的。結果は通常の DXC ディスクキャッシュ
// （DxcShaderCache）にも保存されるので、受け取られなかった要求も無駄にはならない。
namespace DxcShaderWarmup
{
    // カレントディレクトリと CachePaths の準備が済んだ後、シェーダーのコンパイルより前に 1 回呼ぶ。
    // DX12_DISABLE_SHADER_WARMUP=1 なら何もしない。
    void Start();

    // 起動処理（ウィンドウ表示まで）が終わったら呼ぶ。記録をやめてマニフェストを保存し、
    // まだ受け取られていない結果を解放する。未着手の要求のコンパイルは続ける（ディスクキャッシュを温める）。
    void FinishStartup();

    // 終了時に呼ぶ。未着手の要求を取り消す（実行中の 1 本は終了処理と並行して走り切るか、プロセス終了で止まる）。
    void Shutdown();

    // 引数一式（先頭はソースファイル名）から要求を識別するキーを作る。
    uint64_t RequestKey(const std::vector<std::wstring>& arguments);

    // 起動中の要求を記録する（起動処理の終了後は何もしない）。
    void RecordRequest(uint64_t key, const std::vector<std::wstring>& arguments);

    // ワーカーがこの要求を受け持っていれば結果を受け取って true を返す（実行中なら完了まで待つ）。
    // まだ着手していなければ取り消して false を返し、呼び出し側が自分でコンパイルする。
    bool TryTakeResult(uint64_t key, ID3DBlob** code, ID3DBlob** errorMessages, HRESULT& result);

    // DxcCompileWithArguments が実行中のコンパイルを数える（どのスレッドからでも呼べる）。
    void BeginCompile();
    void EndCompile();

    // 先行コンパイルの未着手・実行中の要求、またはどこかのスレッドで実行中の DXC コンパイルがあれば true。
    // 起動時のローディング画面を、裏のコンパイルが終わるまで出しておくのに使う。
    bool HasPendingWork();

    // ビルド時のシェーダーのクック（UE の Shader Cook と同じ考え方）。
    // 前回の起動で記録したマニフェストの要求をすべてコンパイルしてディスクキャッシュに入れ、終わるまで待つ。
    // 次の起動では同じ要求がキャッシュに当たり、シェーダーを変えた後の初回起動でもコンパイル待ちがなくなる。
    // Start とは別に使う（記録も結果の受け渡しもしない）。戻り値はマニフェストの要求数。
    size_t CookManifest(unsigned threadCount);
} // namespace DxcShaderWarmup
