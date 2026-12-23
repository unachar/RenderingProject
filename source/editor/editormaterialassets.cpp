#include "pch.h"
#include "editorpreferences.h"
#include "assetthumbnailmanager.h"
#include "editorwidgets.h"
#include "editorworkspace.h"
#include "imguimanager.h"
#include "materialmanager.h"
#include "materialopticsui.h"
#include "materialpreview.h"
#include "materialgrapheditor.h"
#include "materialvalidation.h"
#include "graphicslog.h"
#include <imgui_internal.h>
#include "editorwidgets.h"
#include "world.h"
#include "camera.h"
#include <DirectXCollision.h>

namespace
{
    struct MaterialEdit
    {
        AssetHandle Handle = 0;
        MaterialAssetData Before;
    };

    AssetHandle openMaterial = 0;
    AssetHandle requestedMaterial = 0;
    bool closeRequested = false;
    bool promptRequested = false;
    bool editorFocused = false;
    bool showMaterialGraph = true;
    bool focusEditorRequested = false;
    bool pendingEdit = false;
    MaterialEdit editStart;
    unordered_map<AssetHandle, vector<MaterialAssetData>> materialUndo;
    unordered_map<AssetHandle, vector<MaterialAssetData>> materialRedo;
    EntityID dropEntity = g_kINVALID_ENTITY;
    AssetHandle dropMaterial = 0;

    const AssetDragPayload* ReadPayload(const ImGuiPayload* payload, AssetType expected)
    {
        if (!payload || payload->DataSize != sizeof(AssetDragPayload))
        {
            return nullptr;
        }
        const auto* asset = static_cast<const AssetDragPayload*>(payload->Data);
        if (asset->Type != expected || MaterialManager::Registry().TypeOf(asset->Handle) != expected)
        {
            return nullptr;
        }
        return asset;
    }

    string AssetName(AssetHandle handle, const char* empty)
    {
        if (handle == 0)
        {
            return empty;
        }
        const auto path = MaterialManager::Registry().Resolve(handle);
        if (path.empty())
        {
            return "Missing: " + FormatAssetHandle(handle);
        }
        return path.filename().generic_string();
    }

    bool DrawTextureSlot(const char* label, AssetHandle& handle, bool allowNoise = false)
    {
        ImGui::PushID(label);
        const auto name = AssetName(handle, "未設定");
        ImGui::Button(name.c_str(), ImVec2(-40, 0));
        if (allowNoise)
        {
            ImGui::SetItemTooltip("通常のテクスチャ、または .noise をドロップ。ノイズは描画時に計算します。");
        }
        const auto textureMinimum = ImGui::GetItemRectMin();
        const auto textureMaximum = ImGui::GetItemRectMax();
        MaterialValidation::CaptureDropTarget(label, textureMinimum.x, textureMinimum.y, textureMaximum.x,
                                              textureMaximum.y);
        if (MaterialValidation::Enabled() && strcmp(label, "Normal") == 0 && ImGui::GetDragDropPayload())
        {
            WriteGraphicsLog("Material UI trace: Normal rect=%.1f,%.1f..%.1f,%.1f hovered=%d mouse=%.1f,%.1f\n",
                             textureMinimum.x, textureMinimum.y, textureMaximum.x, textureMaximum.y,
                             ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem),
                             ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y);
        }
        bool changed = false;
        if (ImGui::BeginDragDropTarget())
        {
            const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType);
            const auto* asset = ReadPayload(payload, AssetType::Texture);
            if (!asset && allowNoise)
            {
                asset = ReadPayload(payload, AssetType::Noise);
            }
            if (MaterialValidation::Enabled())
            {
                WriteGraphicsLog("Material UI trace: Texture target accepted=%d\n", asset != nullptr);
            }
            if (asset)
            {
                handle = asset->Handle;
                changed = true;
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("X"))
        {
            handle = 0;
            changed = true;
        }
        ImGui::PopID();
        return changed;
    }

    void FinishMaterialEdit()
    {
        if (pendingEdit)
        {
            if (MaterialManager::GetRuntime(editStart.Handle).Editing != editStart.Before)
            {
                materialUndo[editStart.Handle].push_back(editStart.Before);
                materialRedo[editStart.Handle].clear();
            }
            pendingEdit = false;
        }
    }
}

void ImGuiManager::OpenMaterialAsset(AssetHandle handle)
{
    if (handle == 0 || MaterialManager::Registry().TypeOf(handle) != AssetType::Material)
    {
        return;
    }
    // Opening an asset can happen before the first editor update (startup and validation).
    // Register areas before posting a request, otherwise workspace initialization drops it.
    InitializeWorkspaces();
    FinishMaterialEdit();
    if (openMaterial != 0 && openMaterial != handle && (MaterialManager::GetRuntime(openMaterial).Dirty ||
        MaterialGraphEditor::HasUnsavedChanges(openMaterial)))
    {
        requestedMaterial = handle;
        closeRequested = false;
        promptRequested = true;
        return;
    }
    openMaterial = handle;
    if (MaterialValidation::Enabled())
    {
        // The material asset UI validation exercises the Properties controls.
        showMaterialGraph = false;
    }
    EditorWorkspaceManager::Get().Registry().ShowEditorType("material");
    m_ShowMaterialEditorWindow = true;
    focusEditorRequested = true;
}

bool ImGuiManager::MaterialEditorHasFocus()
{
    return editorFocused && openMaterial != 0 &&
           EditorWorkspaceManager::Get().Registry().IsTypeVisible("material");
}

void ImGuiManager::BeginMaterialEditorFrame()
{
    editorFocused = false;
    MaterialGraphEditor::BeginFrame();
}

void ImGuiManager::MaterialEditorUndo(bool redo)
{
    if (MaterialGraphEditor::HasFocus())
    {
        MaterialGraphEditor::Undo(redo);
        return;
    }
    FinishMaterialEdit();
    if (openMaterial == 0)
    {
        return;
    }
    auto* source = &materialUndo[openMaterial];
    auto* destination = &materialRedo[openMaterial];
    if (redo)
    {
        swap(source, destination);
    }
    if (source->empty())
    {
        return;
    }
    const auto editing = source->back();
    auto& runtime = MaterialManager::GetRuntime(openMaterial);
    const auto current = runtime.Editing;
    if (MaterialManager::SetEditing(openMaterial, editing))
    {
        source->pop_back();
        destination->push_back(current);
    }
}

void ImGuiManager::DrawMaterialEditorWindow()
{
    if (openMaterial == 0)
    {
        DrawLegacyMaterialEditorWindow();
        return;
    }
    auto& runtime = MaterialManager::GetRuntime(openMaterial);
    const auto name = AssetName(openMaterial, "Default");
    string title = "Material: " + name;
    if (runtime.Dirty || MaterialGraphEditor::HasUnsavedChanges(openMaterial))
    {
        title += " *";
    }
    title += "###MaterialAssetEditor";
    bool visible = true;
    ImGui::SetNextWindowSize(ImVec2(840, 560), ImGuiCond_FirstUseEver);
    if (focusEditorRequested)
    {
        ImGui::SetNextWindowFocus();
    }
    const bool expanded = EditorWindowRegistry::BeginEditorWindow(title.c_str(), &visible);
    editorFocused |= ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (expanded && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsWindowAppearing())
    {
        // Initial docking resolves tab selection after the first submission.
        focusEditorRequested = false;
    }
    if (!visible)
    {
        FinishMaterialEdit();
        closeRequested = true;
        requestedMaterial = 0;
        promptRequested = true;
    }
    if (!expanded)
    {
        ImGui::End();
        return;
    }
    if (ImGui::Button("Save"))
    {
        FinishMaterialEdit();
        if (MaterialGraphEditor::Save(openMaterial))
        {
            MaterialManager::Save(openMaterial);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
    {
        FinishMaterialEdit();
        const auto before = runtime.Editing;
        MaterialGraphEditor::Revert(openMaterial);
        if (MaterialManager::Revert(openMaterial) && before != runtime.Editing)
        {
            materialUndo[openMaterial].push_back(before);
            materialRedo[openMaterial].clear();
        }
    }
    const auto revertMinimum = ImGui::GetItemRectMin();
    const auto revertMaximum = ImGui::GetItemRectMax();
    MaterialValidation::CaptureDropTarget("Revert", revertMinimum.x, revertMinimum.y, revertMaximum.x, revertMaximum.y);
    ImGui::SameLine();
    if (ImGui::Button("Close Material"))
    {
        FinishMaterialEdit();
        closeRequested = true;
        requestedMaterial = 0;
        promptRequested = true;
    }

    if (editorFocused && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
    {
        FinishMaterialEdit();
        if (MaterialGraphEditor::Save(openMaterial))
        {
            MaterialManager::Save(openMaterial);
        }
    }
    ImGui::SameLine();
    if (ImGui::Selectable("Graph", showMaterialGraph, 0, ImVec2(64, ImGui::GetFrameHeight())))
    {
        showMaterialGraph = true;
    }
    ImGui::SameLine();
    if (ImGui::Selectable("Properties", !showMaterialGraph, 0, ImVec2(96, ImGui::GetFrameHeight())))
    {
        showMaterialGraph = false;
    }
    if (showMaterialGraph)
    {
        ImGui::Separator();
        // UE のマテリアルエディターと同じく、左にプレビュー、右にグラフ。境界はドラッグで幅を変更できる
        // 左パネルは境界のダブルクリックでたたみ、グラフの最大化中は隠す
        static float previewWidth = 300.0f;
        static bool previewCollapsed = false;
        const float paneHeight = (std::max)(ImGui::GetContentRegionAvail().y, 1.0f);
        if (MaterialGraphEditor::IsGraphMaximized())
        {
            // グラフだけを表示する
        }
        else if (previewCollapsed)
        {
            if (ImGui::Button("›##ExpandGraphPreview", ImVec2(ImGui::GetFrameHeight(), paneHeight)))
            {
                previewCollapsed = false;
            }
            ImGui::SetItemTooltip("プレビューパネルを開く");
            ImGui::SameLine(0.0f, 2.0f);
        }
        else
        {
            const float total = ImGui::GetContentRegionAvail().x;
            previewWidth = clamp(previewWidth, 160.0f, (std::max)(160.0f, total - 240.0f));
            ImGui::BeginChild("GraphPreviewPane", ImVec2(previewWidth, 0), ImGuiChildFlags_Borders);
            MaterialGraphEditor::DrawPreviewPanel(openMaterial);
            ImGui::EndChild();
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::InvisibleButton("##GraphPreviewSplitter", ImVec2(6.0f, paneHeight));
            if (ImGui::IsItemHovered() || ImGui::IsItemActive())
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            }
            ImGui::SetItemTooltip("ドラッグで幅を変更 / ダブルクリックでたたむ");
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                previewCollapsed = true;
            }
            if (ImGui::IsItemActive())
            {
                previewWidth += ImGui::GetIO().MouseDelta.x;
            }
            ImGui::SameLine(0.0f, 0.0f);
        }
        ImGui::BeginChild("GraphCanvasPane", ImVec2(0, 0));
        MaterialGraphEditor::Draw(openMaterial);
        ImGui::EndChild();
        ImGui::End();
        return;
    }
    ImGui::SameLine();
    MaterialPreview::DrawControls();
    ImGui::Separator();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::BeginChild("MaterialPreview", ImVec2(width * 0.54f, -ImGui::GetTextLineHeightWithSpacing()), true);
    MaterialPreview::DrawImage(openMaterial);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("Properties", ImVec2(0, -ImGui::GetTextLineHeightWithSpacing()));
    MaterialAssetData editing = runtime.Editing;
    bool changed = false;
    EditorPreferences::BeginSettings();
    if (EditorPreferences::SectionHeader("Surface", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextUnformatted("Shader: PBR");
        int surface = static_cast<int>(editing.Surface);
        if (ImGui::Combo("Surface Type", &surface, "Opaque\0Masked\0Transparent\0"))
        {
            editing.Surface = static_cast<MaterialSurface>(surface);
            if (editing.Surface == MaterialSurface::Transparent)
            {
                editing.DepthWrite = false;
            }
            changed = true;
        }
    }
    if (EditorPreferences::SectionHeader("Base Color", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= ImGui::ColorEdit3("Color", editing.BaseColor.data());
        float transparency = 1.0f - editing.BaseColor[3];
        if (ImGui::SliderFloat("Coverage Transparency", &transparency, 0, 1))
        {
            editing.BaseColor[3] = 1.0f - transparency;
            if (transparency > 0.0f)
            {
                editing.Surface = MaterialSurface::Transparent;
                editing.DepthWrite = false;
            }
            changed = true;
        }
        ImGui::SetItemTooltip(
            "Coverage transparency, not optical transmission. For glass use Transmission=1 and Transparency=0.");
        const auto transparencyMinimum = ImGui::GetItemRectMin();
        const auto transparencyMaximum = ImGui::GetItemRectMax();
        MaterialValidation::CaptureDropTarget("Transparency", transparencyMinimum.x, transparencyMinimum.y,
                                              transparencyMaximum.x, transparencyMaximum.y);
        changed |= DrawTextureSlot("Base Color", editing.Textures[0], true);
    }
    if (EditorPreferences::SectionHeader("Metallic / Roughness", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= ImGui::SliderFloat("Metallic", &editing.Metallic, 0, 1);
        changed |= ImGui::SliderFloat("Roughness", &editing.Roughness, 0, 1);
        ImGui::TextDisabled("Texture: R = Metallic / G = Roughness");
        changed |= DrawTextureSlot("Metallic Roughness", editing.Textures[2]);
    }
    if (EditorPreferences::SectionHeader("Normal", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= DrawTextureSlot("Normal", editing.Textures[1], true);
        changed |= ImGui::SliderFloat("Strength", &editing.NormalScale, 0, 8);
    }
    if (EditorPreferences::SectionHeader("Parallax Occlusion Mapping", EditorPreferences::DetailLevel::Advanced))
    {
        changed |= DrawTextureSlot("Height (POM)", editing.Textures[5], true);
        changed |= ImGui::SliderFloat("Parallax Depth", &editing.ParallaxDepth, 0.0f, 0.2f, "%.3f");
        changed |= ImGui::SliderFloat("Parallax Steps", &editing.ParallaxSteps, 8, 1024, "%.0f",
                                      ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        ImGui::TextDisabled("Height: white = top, black = recessed. Depth 0 disables POM.");
        ImGui::TextDisabled("Supported on opaque PBR materials.");
        if (editing.Textures[5] != 0)
        {
            if (editing.Surface != MaterialSurface::Opaque || editing.Transmission > 0.0f)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Surface が Opaque 以外のため POM は無効です。");
            }
            else if (editing.ParallaxDepth <= 0.0f)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Parallax Depth が 0 のため POM は無効です。");
            }
            else if (editing.Textures[1] == 0)
            {
                ImGui::TextDisabled("Normal 未設定: 高さマップから法線を自動生成します。");
            }
        }
    }
    if (EditorPreferences::SectionHeader("Ambient Occlusion", EditorPreferences::DetailLevel::Advanced))
    {
        changed |= DrawTextureSlot("AO", editing.Textures[3]);
        changed |= ImGui::SliderFloat("AO Strength", &editing.AOStrength, 0, 1);
    }
    if (EditorPreferences::SectionHeader("Emission"))
    {
        changed |= ImGui::ColorEdit3("Emission Color", editing.EmissiveColor.data(),
                                     ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
        changed |= ImGui::SliderFloat("Intensity", &editing.EmissiveIntensity, 0, 30);
        changed |= DrawTextureSlot("Emission", editing.Textures[4]);
    }
    if (EditorPreferences::SectionHeader("Shading Model", ImGuiTreeNodeFlags_DefaultOpen))
    {
        int model = static_cast<int>(editing.ShadingModel);
        if (ImGui::Combo("Model", &model, "Standard\0Clear Coat\0Sheen (Cloth)\0Skin\0Hair\0Anisotropic\0"
                                         "Thin Film (IOR 1.33)\0Thin Film (IOR 2.00)\0"))
        {
            editing.ShadingModel = static_cast<uint32_t>(model);
            changed = true;
        }
        if (editing.ShadingModel == MaterialAssetData::ThinFilmLowIor ||
            editing.ShadingModel == MaterialAssetData::ThinFilmHighIor)
        {
            int steps = static_cast<int>(editing.ShadingStrength * 31.0f + 0.5f);
            if (ImGui::SliderInt("Film Thickness", &steps, 0, 31, "%d x 25 nm", ImGuiSliderFlags_AlwaysClamp))
            {
                editing.ShadingStrength = steps / 31.0f;
                changed = true;
            }
            ImGui::TextDisabled("膜厚: %d nm（0 で無効）。PBR の鏡面反射に適用。", steps * 25);
        }
        else
        {
            ImGui::BeginDisabled(editing.ShadingModel == 0);
            changed |= ImGui::SliderFloat("Model Strength", &editing.ShadingStrength, 0, 1);
            ImGui::EndDisabled();
            ImGui::TextDisabled(
                "ClearCoat=塗装の層 / Sheen=布の光沢 / Skin=肌の散乱 / Hair=髪のハイライト / Anisotropic=ヘアライン金属");
        }
    }
    if (EditorPreferences::SectionHeader("Advanced", EditorPreferences::DetailLevel::Debug))
    {
        int cull = static_cast<int>(editing.Cull);
        if (ImGui::Combo("Cull Mode", &cull, "Back\0None\0Front\0"))
        {
            editing.Cull = static_cast<MaterialCull>(cull);
            changed = true;
        }
        changed |= ImGui::Checkbox("Depth Write", &editing.DepthWrite);
        changed |= ImGui::SliderFloat("Alpha Cutoff", &editing.AlphaCutoff, 0, 1);
        int shadowMode = static_cast<int>(editing.ShadowMode);
        if (ImGui::Combo("Shadow Mode", &shadowMode, "None\0Opaque\0AlphaTest\0Transmittance\0Auto\0"))
        {
            editing.ShadowMode = static_cast<MaterialShadowMode>(shadowMode);
            changed = true;
        }
        if (editing.ShadowMode == MaterialShadowMode::AlphaTest)
        {
            changed |= ImGui::SliderFloat("Shadow Cutoff", &editing.ShadowCutoff, 0, 1);
        }
        ImGui::Text("Handle: %s", FormatAssetHandle(openMaterial).c_str());
        ImGui::Text("Runtime revision: %llu", runtime.Revision);
    }
    EditorPreferences::EndSettings();
    const bool opticsChanged =
        MaterialOpticsUI::Draw(editing.IOR, editing.Transmission, editing.Roughness, editing.TransmissionRoughness,
                               editing.Thickness, editing.AbsorptionCoefficient.data());
    changed |= opticsChanged;
    if (editing.Transmission > 0.0f)
    {
        // 描画経路だけを変更し、設定済みの色・粗さ・IOR は上書きしない。
        if (editing.Surface != MaterialSurface::Transparent || editing.DepthWrite)
        {
            editing.Surface = MaterialSurface::Transparent;
            editing.DepthWrite = false;
            changed = true;
        }
        ImGui::TextDisabled("Optical transmission: Transparent path, depth write disabled.");
    }
    if (changed)
    {
        if (!pendingEdit)
        {
            editStart = {openMaterial, runtime.Editing};
            pendingEdit = true;
        }
        MaterialManager::SetEditing(openMaterial, editing);
    }
    if (!ImGui::IsAnyItemActive())
    {
        FinishMaterialEdit();
    }
    ImGui::EndChild();
    if (!runtime.SourceError.empty())
    {
        ImGui::TextColored(ImVec4(1, 0.35f, 0.25f, 1), "%s", runtime.SourceError.c_str());
    }
    if (!runtime.Error.empty())
    {
        ImGui::TextColored(ImVec4(1, 0.35f, 0.25f, 1), "%s", runtime.Error.c_str());
    }
    else
    {
        ImGui::TextDisabled("%s", MaterialManager::Registry().Resolve(openMaterial).generic_string().c_str());
    }
    ImGui::End();
}

void ImGuiManager::DrawMaterialAssetClosePrompt()
{
    if (promptRequested)
    {
        promptRequested = false;
        if (openMaterial != 0 && (MaterialManager::GetRuntime(openMaterial).Dirty ||
            MaterialGraphEditor::HasUnsavedChanges(openMaterial)))
        {
            ImGui::OpenPopup("Material has unsaved changes");
        }
        else
        {
            openMaterial = requestedMaterial;
            if (openMaterial != 0)
            {
                EditorWorkspaceManager::Get().Registry().ShowEditorType("material");
            }
        }
    }
    if (ImGui::BeginPopupModal("Material has unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted("Material has unsaved changes.");
        if (!MaterialManager::GetRuntime(openMaterial).Error.empty())
        {
            ImGui::TextWrapped("%s", MaterialManager::GetRuntime(openMaterial).Error.c_str());
        }
        const char* graphError = MaterialGraphEditor::LastError(openMaterial);
        if (graphError[0] != '\0')
        {
            ImGui::TextWrapped("%s", graphError);
        }
        bool finish = false;
        if (ImGui::Button("Save"))
        {
            finish = MaterialGraphEditor::Save(openMaterial) && MaterialManager::Save(openMaterial);
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard"))
        {
            MaterialManager::Discard(openMaterial);
            MaterialGraphEditor::Revert(openMaterial);
            finish = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
        {
            closeRequested = false;
            requestedMaterial = 0;
            ImGui::CloseCurrentPopup();
        }
        if (finish)
        {
            openMaterial = requestedMaterial;
            if (openMaterial != 0)
            {
                EditorWorkspaceManager::Get().Registry().ShowEditorType("material");
            }
            focusEditorRequested = !closeRequested;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void ImGuiManager::AssignMaterialAsset(EntityID entity, size_t slot, AssetHandle handle)
{
    const auto before = CaptureEntity(entity);
    if (MaterialManager::Assign(entity, slot, handle))
    {
        PushUndoSnapshot(before);
        AddLog("Material assigned: %s / Slot %zu", AssetName(handle, "Legacy").c_str(), slot);
    }
}

void ImGuiManager::DrawMaterialAssetSlots(EntityID entity)
{
    if (!MaterialManager::IsRenderable(entity) || !EditorWidgets::InspectorSection("マテリアルスロット", ImGuiTreeNodeFlags_DefaultOpen))
    {
        return;
    }
    const auto& component = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    const size_t slotCount = MaterialManager::SlotCount(entity);
    for (size_t slot = 0; slot < slotCount; ++slot)
    {
        ImGui::PushID(static_cast<int>(slot));
        const auto handle = MaterialManager::SlotHandle(component, slot);
        // #10 UE と同じく、サムネイル + 名前のスロット。
        //  ・ドロップで差し替え / クリックでプロパティ / ダブルクリックでマテリアルグラフを開く
        const float thumb = ImGui::GetFrameHeight() * 2.4f;
        ImGui::TextDisabled("スロット %zu", slot);
        const ImVec2 slotStart = ImGui::GetCursorScreenPos();
        const float slotWidth = (std::max)(thumb + 40.0f, ImGui::GetContentRegionAvail().x - 34.0f);
        const bool clicked = ImGui::Selectable("##MaterialSlot", false, ImGuiSelectableFlags_AllowDoubleClick,
                                               ImVec2(slotWidth, thumb));
        const auto slotMinimum = ImGui::GetItemRectMin();
        const auto slotMaximum = ImGui::GetItemRectMax();
        const bool slotHovered = ImGui::IsItemHovered();
        {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(slotStart, ImVec2(slotStart.x + thumb, slotStart.y + thumb),
                                ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);
            bool drewThumbnail = false;
            if (handle != 0)
            {
                const auto thumbnail = AssetThumbnailManager::Request(handle, ThumbnailPriority::Visible);
                if (thumbnail.State == ThumbnailState::Ready && thumbnail.Image)
                {
                    draw->AddImage(static_cast<ImTextureID>(thumbnail.GetImGuiTextureID().ptr), slotStart,
                                   ImVec2(slotStart.x + thumb, slotStart.y + thumb));
                    drewThumbnail = true;
                }
            }
            if (!drewThumbnail)
            {
                const char* mark = handle != 0 ? "…" : "－";
                const ImVec2 size = ImGui::CalcTextSize(mark);
                draw->AddText(ImVec2(slotStart.x + (thumb - size.x) * 0.5f, slotStart.y + (thumb - size.y) * 0.5f),
                              ImGui::GetColorU32(ImGuiCol_TextDisabled), mark);
            }
            draw->AddRect(slotStart, ImVec2(slotStart.x + thumb, slotStart.y + thumb),
                          ImGui::GetColorU32(slotHovered ? ImGuiCol_ButtonHovered : ImGuiCol_Border), 3.0f);
            const float textX = slotStart.x + thumb + 8.0f;
            const float lineHeight = ImGui::GetTextLineHeight();
            draw->PushClipRect(ImVec2(textX, slotStart.y), slotMaximum, true);
            draw->AddText(ImVec2(textX, slotStart.y + thumb * 0.5f - lineHeight), ImGui::GetColorU32(ImGuiCol_Text),
                          AssetName(handle, "Legacy / Imported").c_str());
            draw->AddText(ImVec2(textX, slotStart.y + thumb * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                          handle != 0 ? "クリック: プロパティ / ダブルクリック: グラフ" : "マテリアルをドロップして割り当て");
            draw->PopClipRect();
        }
        if (clicked && handle != 0)
        {
            OpenMaterialAsset(handle);
            // クリック = プロパティ、ダブルクリック = マテリアルグラフ
            showMaterialGraph = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }
        if (handle != 0)
        {
            ImGui::SetItemTooltip("%s", MaterialManager::Registry().Resolve(handle).generic_string().c_str());
        }
        MaterialValidation::CaptureDropTarget("Inspector", slotMinimum.x, slotMinimum.y, slotMaximum.x, slotMaximum.y);
        if (ImGui::BeginDragDropTarget())
        {
            const auto* asset = ReadPayload(ImGui::AcceptDragDropPayload(AssetPayloadType), AssetType::Material);
            if (asset)
            {
                AssignMaterialAsset(entity, slot, asset->Handle);
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (thumb - ImGui::GetFrameHeight()) * 0.5f);
        if (ImGui::Button("X", ImVec2(24.0f, 0.0f)))
        {
            AssignMaterialAsset(entity, slot, 0);
        }
        ImGui::SetItemTooltip("割り当てを外す（Legacy に戻す）");
        ImGui::PopID();
    }
}

void ImGuiManager::DrawMaterialDropTarget()
{
    if (MaterialValidation::Enabled() && ImGui::GetDragDropPayload())
    {
        WriteGraphicsLog("Material UI trace: Scene hovered=%d mouse=%.1f,%.1f\n",
                         ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem),
                         ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y);
        const auto& context = *ImGui::GetCurrentContext();
        WriteGraphicsLog("Material UI trace: hoveredWindow=%s sceneRect=%.1f,%.1f..%.1f,%.1f\n",
                         context.HoveredWindow ? context.HoveredWindow->Name : "none", context.LastItemData.Rect.Min.x,
                         context.LastItemData.Rect.Min.y, context.LastItemData.Rect.Max.x,
                         context.LastItemData.Rect.Max.y);
    }
    if (ImGui::BeginDragDropTarget())
    {
        const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType, ImGuiDragDropFlags_AcceptBeforeDelivery);
        const auto* asset = ReadPayload(payload, AssetType::Material);
        const auto* texture = ReadPayload(payload, AssetType::Texture);
        if (texture && payload->IsDelivery())
        {
            ImVec2 mouse = ImGui::GetIO().MousePos;
            mouse.x -= m_SceneViewPos.x;
            mouse.y -= m_SceneViewPos.y;
            PlaceAssetInScene(MaterialManager::Registry().Resolve(texture->Handle), mouse);
        }

        if (asset)
        {
            ImVec2 mouse = ImGui::GetIO().MousePos;
            mouse.x -= m_SceneViewPos.x;
            mouse.y -= m_SceneViewPos.y;
            XMVECTOR origin;
            XMVECTOR direction;
            EntityID target = g_kINVALID_ENTITY;
            float nearest = FLT_MAX;
            if (GetSceneViewRay(mouse, origin, direction))
            {
                for (EntityID entity : World::GetView<TransformComponent>())
                {
                    XMFLOAT3 center;
                    XMFLOAT3 extents;
                    if (!EditorWidgets::GetLocalAabb(entity, center, extents))
                    {
                        continue;
                    }
                    BoundingOrientedBox local(center, extents, XMFLOAT4(0, 0, 0, 1));
                    BoundingOrientedBox world;
                    local.Transform(world, EditorWidgets::BuildWorldMatrix(
                                               ComponentManager::GetComponentUnchecked<TransformComponent>(entity)));
                    float distance;
                    if (world.Intersects(origin, direction, distance) && distance < nearest)
                    {
                        target = entity;
                        nearest = distance;
                    }
                }
            }
            if (MaterialValidation::Enabled())
            {
                WriteGraphicsLog("Material UI trace: picked=%u renderable=%d delivery=%d\n", target,
                                 MaterialManager::IsRenderable(target), payload->IsDelivery());
            }
            if (MaterialManager::IsRenderable(target))
            {
                ImGui::SetTooltip("%s: Materialを適用", GetEntityDisplayName(target));
                // 対象の実際の境界を投影し、ホバー中のエンティティにハイライトを追従させる。
                XMFLOAT3 center;
                XMFLOAT3 extents;
                if (EditorWidgets::GetLocalAabb(target, center, extents))
                {
                    XMMATRIX view;
                    XMMATRIX projection;
                    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
                    const auto world = EditorWidgets::BuildWorldMatrix(
                        ComponentManager::GetComponentUnchecked<TransformComponent>(target));
                    ImVec2 minimum(FLT_MAX, FLT_MAX);
                    ImVec2 maximum(-FLT_MAX, -FLT_MAX);
                    for (int corner = 0; corner < 8; ++corner)
                    {
                        const float x = center.x + ((corner & 1) ? extents.x : -extents.x);
                        const float y = center.y + ((corner & 2) ? extents.y : -extents.y);
                        const float z = center.z + ((corner & 4) ? extents.z : -extents.z);
                        XMFLOAT3 screen;
                        XMStoreFloat3(&screen, XMVector3Project(XMVectorSet(x, y, z, 1), m_SceneViewPos.x,
                                                                m_SceneViewPos.y, m_SceneViewSize.x, m_SceneViewSize.y,
                                                                0, 1, projection, view, world));
                        minimum.x = min(minimum.x, screen.x);
                        minimum.y = min(minimum.y, screen.y);
                        maximum.x = max(maximum.x, screen.x);
                        maximum.y = max(maximum.y, screen.y);
                    }
                    ImGui::GetWindowDrawList()->AddRect(minimum, maximum, IM_COL32(70, 210, 255, 255), 3, 0, 2);
                }
                if (payload->IsDelivery())
                {
                    if (MaterialManager::SlotCount(target) == 1)
                    {
                        AssignMaterialAsset(target, 0, asset->Handle);
                    }
                    else
                    {
                        dropEntity = target;
                        dropMaterial = asset->Handle;
                        ImGui::OpenPopup("マテリアルスロットを選択");
                    }
                }
            }
            else
            {
                ImGui::SetTooltip("Material cannot be assigned to this entity.");
                if (payload->IsDelivery())
                {
                    AddLog("Material cannot be assigned to this entity.");
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("マテリアルスロットを選択"))
    {
        const size_t slotCount = MaterialManager::SlotCount(dropEntity);
        for (size_t slot = 0; slot < slotCount; ++slot)
        {
            if (ImGui::Selectable(("スロット " + to_string(slot)).c_str()))
            {
                AssignMaterialAsset(dropEntity, slot, dropMaterial);
            }
        }
        ImGui::EndPopup();
    }
}

