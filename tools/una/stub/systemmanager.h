#pragma once
struct SystemManager
{
    template <typename T> static T* GetSystem() { return nullptr; }
};
