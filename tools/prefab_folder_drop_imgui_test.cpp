// Headless x64 MSVC in a temporary cwd: cl /O2 /std:c++20 /EHsc /utf-8
// /DIMGUI_DEFINE_MATH_OPERATORS /I<repo>/External/ImGUI this file plus
// imgui.cpp, imgui_draw.cpp, imgui_tables.cpp, imgui_widgets.cpp.
// Uses the same ImGui target shapes as the Asset Browser: a child folder item
// and its containing list's background. No native window or assets are opened.
#include <imgui_internal.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <initializer_list>

struct Ref { uint32_t Id; uint64_t Generation; };
static int destination;
static int deliveries;
static ImVec2 sourceCenter, folderCenter, emptyPoint;

void Accept(int target)
{
    if (const auto* payload = ImGui::AcceptDragDropPayload("SCENE_ENTITIES"))
    {
        Ref root{};
        if (payload->DataSize != sizeof(root))
            std::abort();
        std::memcpy(&root, payload->Data, sizeof(root));
        if (root.Id != 11 || root.Generation != 29)
            std::abort();
        ++deliveries;
        destination = target;
    }
}

void Draw(ImVec2 pos, bool down, bool showFolder)
{
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(pos.x, pos.y);
    if (down != io.MouseDown[0])
        io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10));
    ImGui::SetNextWindowSize(ImVec2(150, 135));
    ImGui::Begin("Hierarchy", nullptr, ImGuiWindowFlags_NoTitleBar);
    ImGui::Selectable("Object", false, ImGuiSelectableFlags_None, ImVec2(115, 24));
    sourceCenter = (ImGui::GetItemRectMin() + ImGui::GetItemRectMax()) * 0.5f;
    if (ImGui::BeginDragDropSource())
    {
        // A later selection has a different id; only the first payload is retained.
        const Ref root = ImGui::GetDragDropPayload() ? Ref{99, 55} : Ref{11, 29};
        ImGui::SetDragDropPayload("SCENE_ENTITIES", &root, sizeof(root), ImGuiCond_Once);
        ImGui::TextUnformatted("Prefab");
        ImGui::EndDragDropSource();
    }
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(230, 10));
    ImGui::SetNextWindowSize(ImVec2(320, 240));
    ImGui::Begin("Assets", nullptr, ImGuiWindowFlags_NoTitleBar);
    ImGui::BeginChild("List", ImVec2(0, 0));
    if (showFolder)
    {
        ImGui::Selectable("Folder", false, ImGuiSelectableFlags_None, ImVec2(90, 24));
        folderCenter = (ImGui::GetItemRectMin() + ImGui::GetItemRectMax()) * 0.5f;
        if (ImGui::BeginDragDropTarget())
        {
            Accept(2);
            ImGui::EndDragDropTarget();
        }
    }
    if (auto* list = ImGui::GetCurrentWindow())
    {
        emptyPoint = ImVec2(list->InnerRect.GetCenter().x, list->InnerRect.Max.y - 16);
        if (ImGui::BeginDragDropTargetCustom(list->InnerRect, ImGui::GetID("AssetListBackgroundDrop")))
        {
            Accept(1);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
}

int main()
{
    for (bool folders : {false, true})
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(640, 480);
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        deliveries = destination = 0;
        Draw(ImVec2(15, 15), false, folders);
        Draw(sourceCenter, false, folders);
        Draw(sourceCenter, true, folders);
        Draw(sourceCenter + ImVec2(12, 0), true, folders);
        const auto where = folders ? folderCenter : emptyPoint;
        Draw(where, true, folders);
        Draw(where, true, folders);
        Draw(where, false, folders);
        std::printf("%s: %d deliveries to %d\n", folders ? "folder cell" : "empty asset list", deliveries, destination);
        if (deliveries != 1 || destination != (folders ? 2 : 1))
            return EXIT_FAILURE;
        ImGui::DestroyContext();
    }
}
