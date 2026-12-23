#pragma once
// Text and binary streams are the same outside Windows.
#include <cstdio>
#define _O_BINARY 0
#define _fileno(stream) 0
inline int _setmode(int, int) { return 0; }
