#pragma once
// 小さな常駐スレッドプール。評価スレッドから呼ばれ、呼び出し側も仕事を手伝う。
#include <atomic>
#include <cstddef>
#include <functional>

namespace GeoNodes
{
    // [0, count) を grain ごとに分けて fn(begin, end) を並列に実行する。count <= grain なら呼び出しスレッドだけで行う。
    // ネストした呼び出しは直列になる（デッドロックしない）。fn の例外は呼び出し元へ投げ直す。
    void ParallelFor(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn);
    unsigned ParallelWorkers();
}
