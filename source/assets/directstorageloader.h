#pragma once
#include <windows.h>
#include <d3d12.h>
#include <cstdint>
#include <filesystem>
#include <vector>

// =====================================================================================================
// DirectStorageLoader：VG 以外の読み込み（ベイク済みモデルなど）を DirectStorage で行う。
//  ・ReadFile：ファイル → メモリ（スレッドごとのキュー。ワーカースレッドから並列に呼べる）
//  ・UploadBuffers：メモリ → GPU バッファ。全リクエストを 1 回の Submit にまとめ、DirectStorage の
//    ステージングとコピーキューで転送する（直接キューのアップロード用コマンドとアップロードヒープを使わない）
//  dstorage.dll が無い / 失敗したときは false を返す（呼び出し側が従来の方法で読む・転送する）。
// =====================================================================================================
namespace DirectStorageLoader
{
    bool Available();

    // [offset, offset + bytes) を destination へ読む。DirectStorage が使えなければ通常のファイル読み込み
    bool ReadFile(const std::filesystem::path& path, uint64_t offset, uint64_t bytes, void* destination);
    // ファイル全体を読む
    bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& bytes, uint64_t maximumBytes);

    struct BufferUpload
    {
        ID3D12Resource* Destination = nullptr; // D3D12_RESOURCE_STATE_COMMON のバッファ
        uint64_t DestinationOffset = 0;
        const void* Source = nullptr;          // 完了まで有効なメモリ
        uint64_t Bytes = 0;
    };
    // 完了まで待つ。false なら一部でも失敗（呼び出し側が従来のアップロードでやり直す）
    bool UploadBuffers(ID3D12Device* device, const std::vector<BufferUpload>& uploads);

    struct Statistics
    {
        bool Available = false;
        uint64_t FileReads = 0;
        uint64_t FileBytes = 0;
        uint64_t FileFallbacks = 0;
        uint64_t Uploads = 0;       // UploadBuffers の回数
        uint64_t UploadRequests = 0; // 分割後のリクエスト数
        uint64_t UploadBytes = 0;
        uint64_t UploadFailures = 0;
        double ReadMilliseconds = 0.0;
        double UploadMilliseconds = 0.0;
    };
    Statistics GetStatistics();
    void Shutdown();
} // namespace DirectStorageLoader
