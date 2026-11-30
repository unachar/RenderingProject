#pragma once
#include "rendertypes.h"
#include <d3d12.h>
#include <filesystem>
#include <string>

// ============================================================================
// PostProcessMaterial：マテリアルグラフ（Material Domain = Post Process）で描く画面全体のポストプロセス
//  ・UE の Post Process Material と同じく、Material Output の Emissive Color が画面の最終色になる
//  ・Blendable Location = Before Tonemapping：線形 HDR のシーンを読み、出力をエンジンがトーンマップする
//                         After Tonemapping ：トーンマップ済みの色を読み、出力をそのまま表示する
//  ・グラフは専用のピクセルシェーダーに生成し（MaterialGraphCompiler::GeneratePostProcess）、
//    従来のポストプロセスと同じルートシグネチャで描く（追加のバインドは不要）
//  ・コンパイルは裏のスレッドで行う。できるまで / 失敗したときは nullptr を返すので、呼び出し側は従来のシェーダーで描く
//  ・グラフのファイルが更新されたら作り直す（マテリアルグラフエディターで保存すると画面に反映される）
// ============================================================================
namespace PostProcessMaterial
{
    // 組み込みのポストプロセス（カメラの PostProcessType）に対応するマテリアル（asset/PostEffect）
    std::filesystem::path BuiltInMaterial(PostProcessType type);

    // マテリアル（*.material / *.material.graph.json）の PSO。準備中 / 失敗は nullptr
    ID3D12PipelineState* Acquire(const std::filesystem::path& material, ID3D12Device* device,
                                 ID3D12RootSignature* rootSignature, DXGI_FORMAT format);

    // エディター表示用の状態（空 = 正常）
    std::string Status(const std::filesystem::path& material);

    // ルートシグネチャ / 出力フォーマットを作り直したときに呼ぶ
    void Reset();
} // namespace PostProcessMaterial
