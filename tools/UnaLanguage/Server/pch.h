#pragma once
// UNA 言語サーバー用のプリコンパイル済みヘッダー代わり。
// source/scripting の unaapi.cpp / unalexer.cpp / unacompiler.cpp は "pch.h" を先頭で読むため、
// エンジン本体の pch.h（D3D12 などに依存）の代わりに、必要な標準ヘッダーだけをここで用意する。
#define NOMINMAX
#include <windows.h>
#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace DirectX;
using namespace std;
