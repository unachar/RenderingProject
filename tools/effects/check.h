#pragma once
#include <cstdio>
#include <string>

inline int g_Checks = 0;
inline int g_Failures = 0;

inline bool Check(bool ok, const std::string& what)
{
    ++g_Checks;
    if (!ok)
    {
        ++g_Failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
    return ok;
}
