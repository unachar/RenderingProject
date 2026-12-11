#pragma once

void WriteGraphicsLog(const char* format, ...);

// DX12_STARTUP_TIMING=1 のとき true。起動時のシェーダー・PSO の所要時間を記録するかどうかの判定に使う。
bool IsStartupTimingEnabled();

// 書き込み先のログファイルを変える（既定は Data/Logs/init_log.txt）。最初の書き込みより前に呼ぶ。
// エディターとして起動しない補助モード（ビルド時のシェーダーのクックなど）が、前回の起動ログを消さないために使う。
void SetGraphicsLogFile(const char* path);
