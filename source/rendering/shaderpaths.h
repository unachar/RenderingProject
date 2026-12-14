#pragma once
#include "rendererstate.h"
#include <string>
#include <string_view>

bool RendererPathEndsWith(const string& value, const char* suffix);
// 戻り値は入力パス全体またはリテラルを参照する。保持する場合は所有版を使う。
std::string_view ResolvePixelShaderPathView(std::string_view psPath, RenderMode renderMode);
string ResolvePixelShaderPathForRenderMode(const string& psPath, RenderMode renderMode);
