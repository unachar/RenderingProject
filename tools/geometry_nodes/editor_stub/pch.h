#pragma once
// エディターの外枠（editorworkspace.cpp / editorpreferences.cpp）を Windows 以外でビルドするための最小の代わり
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
using namespace std;
#define sscanf_s sscanf // 数値だけを読む使い方なので同じ意味になる
