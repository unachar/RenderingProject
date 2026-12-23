#pragma once
#include <imgui.h>
#include "imguimanager.h"
namespace EditorWidgets
{
    // Same behaviour as source/editor/editorwidgets.cpp.
    inline void SameLineIfFits(float nextWidth)
    {
        const float right = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + nextWidth;
        if (right <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
    }
    inline void NextCheckboxOnRow(const char* label)
    {
        SameLineIfFits(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label, nullptr, true).x);
    }
    inline void ApplyLightEntityToRuntime(EntityID) {}
}
