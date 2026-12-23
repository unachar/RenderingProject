#pragma once
struct ProjectManager
{
    inline static bool s_Playing = false;
    static bool IsPlaying() { return s_Playing; }
    static void TogglePlay() { s_Playing = !s_Playing; }
};
