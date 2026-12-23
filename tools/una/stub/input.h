#pragma once
#include <set>
#include <windows.h>

struct Input
{
    inline static std::set<int> s_Held, s_Pressed;
    static bool IsKeyHeld(int key) { return s_Held.contains(key); }
    static bool IsKeyPress(int key) { return s_Pressed.contains(key); }
    static bool IsKeyRelease(int) { return false; }
    static POINT GetMouseDelta() { return {}; }
};
