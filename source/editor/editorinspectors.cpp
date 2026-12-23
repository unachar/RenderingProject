#include "pch.h"
#include "editorpreferences.h"
#include "editorworkspace.h"
#include "materialmanager.h"
#include "assetthumbnailmanager.h"
#include "modelmeshtable.h"
#include "materialopticsui.h"
#include "proceduralio.h"
#include "proceduralscene.h"
#include "effects/niagarascene.h"
#include "unacodespacewindow.h"
#include "unablueprintwindow.h"
#include "systems/scriptsystem.h"
#include "animationpreviewwindow.h"
#include "imguimanager.h"
#include "geometrynodewindow.h"
#include "editorqol.h"
#include "editorshell.h"
#include "editoricons.h"
#include "world.h"
#include "editorwidgets.h"
#include "camera.h"
#include "frameconstants.h"
#include "graphicsdevice.h"
#include "materialsystem.h"
#include "modelmanager.h"
#include "physicssystem.h"
#include "projectmanager.h"
#include "sun.h"
#include "systemmanager.h"
#include "texturemanager.h"
#include "timelinesystem.h"
#include "light.h"
#include "scenehierarchy.h"
#include "gpuscene/gpuscenechanges.h"
#include "impostorrenderer.h"
#include "livetoonstyle.h"
#include "materialpartresolver.h"
#include <fstream>
#include <array>
#include <unordered_map>
#include <sstream>
#include <iomanip>
#include <string_view>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <DirectXCollision.h>
#include <ImGuizmo.h>
#include "postprocessmaterial.h"

using namespace EditorWidgets;

bool ImGuiManager::AppendTimelineAnimations(TimelineTrackData& track, const vector<filesystem::path>& paths)
{
    bool changed = false;
    for (const auto& path : paths)
    {
        string extension = path.extension().string();
        transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char letter) {
            return static_cast<char>(tolower(letter));
        });
        if (extension != ".vmd")
        {
            AddLog("Timeline: 身体・表情の同時再生にはVMDファイルを指定してください。");
            continue;
        }
        const string relative = MakeRelativeAssetPath(path);
        if (find(track.AnimationPaths.begin(), track.AnimationPaths.end(), relative) == track.AnimationPaths.end())
        {
            track.AnimationPaths.push_back(relative);
            changed = true;
        }
    }
    if (changed)
    {
        track.LoadedAnimationModelId = -1;
        TimeLineSystem::PrepareTrackAnimations(track);
    }
    return changed;
}

bool ImGuiManager::AcceptTimelineAnimationFileDrop(const DroppedFile& file)
{
    if (!m_ShowInspectorWindow || !file.HasPoint)
    {
        return false;
    }
    for (const auto& target : m_TimelineAnimationDropTargets)
    {
        if (ImGui::GetFrameCount() - target.Frame > 2 || target.Entity != m_SelectedEntity ||
            file.Point.x < target.Min.x || file.Point.x >= target.Max.x || file.Point.y < target.Min.y ||
            file.Point.y >= target.Max.y || !ComponentManager::HasComponent<TimelineComponent>(target.Entity))
        {
            continue;
        }
        auto& timeline = ComponentManager::GetComponentUnchecked<TimelineComponent>(target.Entity);
        if (target.TrackIndex >= timeline.Tracks.size())
        {
            return true;
        }
        const auto before = CaptureEntity(target.Entity);
        if (AppendTimelineAnimations(timeline.Tracks[target.TrackIndex], {filesystem::path(file.Path)}))
        {
            BeginUndoCapture(target.Entity, before);
            if (!ProjectManager::IsSimulationRunning())
            {
                TimeLineSystem::EvaluateComponent(timeline);
            }
        }
        return true;
    }
    return false;
}

bool ImGuiManager::DrawTimelineAnimations(EntityID entity, size_t trackIndex, TimelineTrackData& track)
{
    bool changed = false;
    ImGui::TextWrapped(
        "VMDを追加すると同時再生します。身体 → 表情の順に登録してください。空欄では対象モデルの再生設定を使います。");
    if (ImGui::Button("アニメーション (.vmd) をここにドロップ\nクリックしてファイルを選択", ImVec2(-1, 54)))
    {
        filesystem::path path;
        if (ProceduralIO::OpenFileDialog(L"VMD (*.vmd)\0*.vmd\0", path))
        {
            changed |= AppendTimelineAnimations(track, {path});
        }
    }
    if (ImGui::IsItemVisible())
    {
        const auto window = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        const auto minimum = ImGui::GetItemRectMin();
        const auto maximum = ImGui::GetItemRectMax();
        m_TimelineAnimationDropTargets.push_back(
            {entity,
             trackIndex,
             {max(minimum.x, window.x), max(minimum.y, window.y)},
             {min(maximum.x, window.x + size.x), min(maximum.y, window.y + size.y)},
             ImGui::GetFrameCount()});
    }
    if (ImGui::BeginDragDropTarget())
    {
        if (const auto* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
        {
            if (payload->Data && payload->DataSize > 0)
            {
                const string path(static_cast<const char*>(payload->Data),
                                  strnlen_s(static_cast<const char*>(payload->Data), payload->DataSize));
                changed |= AppendTimelineAnimations(track, {filesystem::u8path(path)});
            }
        }
        else if (ImGui::AcceptDragDropPayload("ASSET_MULTI"))
        {
            changed |= AppendTimelineAnimations(track, m_DraggedAssetPaths);
        }
        ImGui::EndDragDropTarget();
    }
    for (size_t index = 0; index < track.AnimationPaths.size();)
    {
        ImGui::PushID(static_cast<int>(index));
        ImGui::TextWrapped("%zu: %s", index + 1, track.AnimationPaths[index].c_str());
        const bool remove = ImGui::SmallButton("削除");
        ImGui::SameLine();
        if (ImGui::SmallButton("上へ") && index > 0)
        {
            swap(track.AnimationPaths[index - 1], track.AnimationPaths[index]);
            changed = true;
        }
        ImGui::PopID();
        if (remove)
        {
            track.AnimationPaths.erase(track.AnimationPaths.begin() + index);
            changed = true;
        }
        else
        {
            ++index;
        }
    }
    if (!track.AnimationError.empty())
    {
        ImGui::TextWrapped("%s", track.AnimationError.c_str());
        if (ImGui::SmallButton("読み込みを再試行"))
        {
            track.LoadedAnimationModelId = -1;
            TimeLineSystem::PrepareTrackAnimations(track);
            changed = true;
        }
    }
    return changed;
}

bool ImGuiManager::AppendLiveMonitorImages(LiveMonitorBinding& monitor, const vector<filesystem::path>& sources)
{
    vector<filesystem::path> images;
    for (const auto& source : sources)
    {
        error_code error;
        if (filesystem::is_directory(source, error))
        {
            vector<filesystem::path> sequence;
            for (filesystem::directory_iterator file(source, error), end; !error && file != end; file.increment(error))
            {
                if (IsTextureFile(file->path()) && file->is_regular_file(error))
                {
                    sequence.push_back(file->path());
                }
            }
            if (!error)
            {
                sort(sequence.begin(), sequence.end());
                images.insert(images.end(), sequence.begin(), sequence.end());
            }
        }
        else if (!error && IsTextureFile(source) && filesystem::is_regular_file(source, error))
        {
            images.push_back(source);
        }
    }
    for (const auto& image : images)
    {
        monitor.Frames.push_back(MakeRelativeAssetPath(image));
    }
    if (images.empty())
    {
        AddLog("LEDモニター: 読み込める画像がありません。PNG / JPG / JPEG / BMP / TGA / DDSを指定してください。");
    }
    return !images.empty();
}

bool ImGuiManager::AcceptLiveMonitorFileDrop(const DroppedFile& file)
{
    if (!m_ShowInspectorWindow || !file.HasPoint)
    {
        return false;
    }
    for (const auto& target : m_LiveMonitorDropTargets)
    {
        if (ImGui::GetFrameCount() - target.Frame > 2 || target.Entity != m_SelectedEntity ||
            file.Point.x < target.Min.x || file.Point.x >= target.Max.x ||
            file.Point.y < target.Min.y || file.Point.y >= target.Max.y ||
            !ComponentManager::HasComponent<TimelineComponent>(target.Entity))
        {
            continue;
        }
        auto& timeline = ComponentManager::GetComponentUnchecked<TimelineComponent>(target.Entity);
        if (target.MonitorIndex >= timeline.Monitors.size())
        {
            return true;
        }
        const auto before = CaptureEntity(target.Entity);
        // OSドロップのパスはDragQueryFileA由来のため、Windowsのコードページで変換する。
        if (AppendLiveMonitorImages(timeline.Monitors[target.MonitorIndex], {filesystem::path(file.Path)}))
        {
            BeginUndoCapture(target.Entity, before);
            if (!ProjectManager::IsSimulationRunning())
            {
                TimeLineSystem::EvaluateComponent(timeline);
            }
            FinalizeUndoCaptureIfIdle(true);
        }
        return true;
    }
    return false;
}

bool ImGuiManager::DrawLiveMonitorFrames(EntityID entity, size_t monitorIndex, LiveMonitorBinding& monitor)
{
    struct FrameDrag
    {
        EntityID Entity;
        size_t Monitor, Frame;
    };
    constexpr const char* framePayloadType = "LIVE_MONITOR_FRAME";
    bool changed = false;
    ImGui::TextWrapped("画像を追加すると末尾に並びます。サムネイルをドラッグして表示順を変更できます。");
    if (ImGui::Button("画像をここにドロップ\nクリックして画像を選択", ImVec2(-1, 54)))
    {
        filesystem::path image;
        if (ProceduralIO::OpenFileDialog(
                L"画像 (*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.dds;*.ktx2)\0*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.dds;*.ktx2\0",
                image))
        {
            changed |= AppendLiveMonitorImages(monitor, {image});
        }
    }
    if (ImGui::IsItemVisible())
    {
        const auto window = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        m_LiveMonitorDropTargets.push_back({entity, monitorIndex,
            {std::max(min.x, window.x), std::max(min.y, window.y)},
            {std::min(max.x, window.x + size.x), std::min(max.y, window.y + size.y)}, ImGui::GetFrameCount()});
    }
    if (ImGui::BeginDragDropTarget())
    {
        vector<filesystem::path> sources;
        if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
        {
            if (payload->DataSize == sizeof(AssetDragPayload))
            {
                const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                if (asset.Type == AssetType::Texture)
                {
                    sources.push_back(MaterialManager::Registry().Resolve(asset.Handle));
                }
            }
        }
        else if (const auto* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
        {
            sources.push_back(filesystem::u8path(static_cast<const char*>(payload->Data)));
        }
        else if (const auto* payload = ImGui::AcceptDragDropPayload("ASSET_DIR"))
        {
            sources.push_back(filesystem::path(static_cast<const wchar_t*>(payload->Data)));
        }
        else if (ImGui::AcceptDragDropPayload("ASSET_MULTI"))
        {
            sources = m_DraggedAssetPaths;
            sort(sources.begin(), sources.end());
        }
        if (!sources.empty())
        {
            changed |= AppendLiveMonitorImages(monitor, sources);
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::Text("登録画像: %zu 枚", monitor.Frames.size());
    int remove = -1, moveFrom = -1, moveTo = -1;
    constexpr float cellWidth = 104.0f;
    constexpr float imageSize = 88.0f;
    const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / cellWidth));
    const float height = std::min(290.0f, 154.0f * static_cast<float>((monitor.Frames.size() + columns - 1) / columns));
    if (!monitor.Frames.empty() && ImGui::BeginChild("Frames", ImVec2(0, height), ImGuiChildFlags_Borders))
    {
        if (ImGui::BeginTable("FrameGrid", columns, ImGuiTableFlags_SizingFixedSame))
        {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>((monitor.Frames.size() + columns - 1) / columns), 150.0f);
            while (clipper.Step())
            {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                {
                    ImGui::TableNextRow(0, 150.0f);
                    for (int column = 0; column < columns; ++column)
                    {
                        const size_t index = static_cast<size_t>(row * columns + column);
                        if (index >= monitor.Frames.size())
                        {
                            break;
                        }
                        ImGui::TableSetColumnIndex(column);
                        ImGui::PushID(static_cast<int>(index));
                        const auto path = filesystem::u8path(monitor.Frames[index]);
                        const auto origin = ImGui::GetCursorScreenPos();
                        ImGui::InvisibleButton("Image", ImVec2(imageSize, imageSize));
                        static unordered_map<string, AssetHandle> handles;
                        auto [cached, inserted] = handles.try_emplace(monitor.Frames[index], 0);
                        if (inserted)
                        {
                            string error;
                            cached->second = MaterialManager::Registry().Register(path, AssetType::Texture, error);
                        }
                        const auto thumbnail = AssetThumbnailManager::Request(cached->second);
                        if (thumbnail.State == ThumbnailState::Ready && thumbnail.Image)
                        {
                            const float scale = imageSize / static_cast<float>(std::max(thumbnail.Image->Width, thumbnail.Image->Height));
                            const ImVec2 size(thumbnail.Image->Width * scale, thumbnail.Image->Height * scale);
                            const ImVec2 top(origin.x + (imageSize - size.x) * 0.5f, origin.y + (imageSize - size.y) * 0.5f);
                            ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(thumbnail.GetImGuiTextureID().ptr),
                                top, ImVec2(top.x + size.x, top.y + size.y));
                        }
                        else
                        {
                            ImGui::GetWindowDrawList()->AddRect(origin, ImVec2(origin.x + imageSize, origin.y + imageSize),
                                ImGui::GetColorU32(ImGuiCol_Border));
                            ImGui::GetWindowDrawList()->AddText(ImVec2(origin.x + 4, origin.y + 34),
                                ImGui::GetColorU32(ImGuiCol_TextDisabled), thumbnail.State == ThumbnailState::Failed ? "読込失敗" : "準備中");
                        }
                        if (ImGui::IsItemHovered())
                        {
                            ImGui::SetTooltip("%s", monitor.Frames[index].c_str());
                        }
                        if (ImGui::BeginDragDropSource())
                        {
                            const FrameDrag drag{entity, monitorIndex, index};
                            ImGui::SetDragDropPayload(framePayloadType, &drag, sizeof(drag));
                            ImGui::Text("画像 %zu", index + 1);
                            ImGui::EndDragDropSource();
                        }
                        if (ImGui::BeginDragDropTarget())
                        {
                            if (const auto* payload = ImGui::AcceptDragDropPayload(framePayloadType))
                            {
                                if (payload->DataSize == sizeof(FrameDrag))
                                {
                                    const auto& drag = *static_cast<const FrameDrag*>(payload->Data);
                                    if (drag.Entity == entity && drag.Monitor == monitorIndex && drag.Frame < monitor.Frames.size())
                                    {
                                        moveFrom = static_cast<int>(drag.Frame);
                                        moveTo = static_cast<int>(index);
                                    }
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                        const auto name = path.filename().u8string();
                        ImGui::Text("%zu", index + 1);
                        ImGui::TextUnformatted(string(name.begin(), name.end()).c_str());
                        if (ImGui::SmallButton("削除"))
                        {
                            remove = static_cast<int>(index);
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndTable();
        }
    }
    if (!monitor.Frames.empty())
    {
        ImGui::EndChild();
    }
    if (remove >= 0)
    {
        monitor.Frames.erase(monitor.Frames.begin() + remove);
        changed = true;
    }
    else if (moveFrom >= 0 && moveTo >= 0 && moveFrom != moveTo)
    {
        string frame = move(monitor.Frames[moveFrom]);
        monitor.Frames.erase(monitor.Frames.begin() + moveFrom);
        monitor.Frames.insert(monitor.Frames.begin() + moveTo, move(frame));
        changed = true;
    }
    return changed;
}

// 何も選んでいないとき：次に何をすればよいかを示す
void ImGuiManager::DrawInspectorEmptyState()
{
    ImGui::Spacing();
    ImGui::TextUnformatted("オブジェクトが選択されていません");
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextDim());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted("アウトライナーかビューポートでクリックすると、ここで設定を編集できます。");
    ImGui::Spacing();
    ImGui::TextUnformatted("新しく置く: ツールバーの「追加」/ ビューポート上で Shift+A");
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void ImGuiManager::SelectAllEditableEntities()
{
    FinalizeUndoCaptureIfIdle(true);
    m_SelectedEntities.clear();
    for (EntityID entity : World::GetView<TransformComponent>())
    {
        if (IsEditableEntity(entity))
        {
            m_SelectedEntities.push_back(entity);
            m_SelectedEntity = entity;
        }
    }
}

// 見出し右端の ⋯ から開く操作メニュー。選択を変えた / 消したら true（以降のプロパティを描かない）
bool ImGuiManager::DrawInspectorActionsMenu()
{
    if (!ImGui::BeginPopup("InspectorActions"))
    {
        return false;
    }
    bool selectionChanged = false;
    const EntityID entity = m_SelectedEntity;
    const bool single = m_SelectedEntities.size() <= 1;
    if (ImGui::MenuItem("名前を変更", "F2", false, single && ComponentManager::HasComponent<NameComponent>(entity)))
    {
        BeginRename(entity);
    }
    if (ImGui::MenuItem("複製", EditorShell::Shortcut("編集", "複製", "Ctrl+D")))
    {
        DuplicateSelectedEntity();
        selectionChanged = true;
    }
    if (ImGui::MenuItem("プレハブとして保存", nullptr, false, CanCreatePrefabFromSelection()))
    {
        selectionChanged = CreatePrefabFromSelection();
    }
    ImGui::SetItemTooltip("コンテンツブラウザーで開いているフォルダーに .prefab を作ります");
    ImGui::Separator();
    if (ImGui::BeginMenu("選択"))
    {
        if (ImGui::MenuItem("すべて選択"))
        {
            SelectAllEditableEntities();
            selectionChanged = true;
        }
        if (ImGui::MenuItem("選択を解除"))
        {
            SelectEntity(g_kINVALID_ENTITY);
            selectionChanged = true;
        }
        ImGui::SeparatorText("個別に選ぶ");
        const float scale = EditorPreferences::Get().UiScale;
        ImGui::BeginChild("SelectionList", ImVec2(260.0f * scale, 240.0f * scale));
        for (EntityID candidate : World::GetView<TransformComponent>())
        {
            if (!IsEditableEntity(candidate))
            {
                continue;
            }
            ImGui::PushID(static_cast<int>(candidate));
            bool selected = IsEntitySelected(candidate);
            if (ImGui::Checkbox(GetEntityDisplayName(candidate), &selected))
            {
                SelectEntity(candidate, true);
                selectionChanged = true;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::EndMenu();
    }
    ImGui::Separator();
    // 取り消しは Ctrl+Z。削除は色と位置（最後）で他の操作と区別する
    ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Error());
    const bool deleteClicked = ImGui::MenuItem("削除（子オブジェクトも含む）", "Delete");
    ImGui::PopStyleColor();
    if (deleteClicked)
    {
        DeleteSelectedEntity();
        selectionChanged = true;
    }
    ImGui::EndPopup();
    return selectionChanged;
}

// 見出し：[種類アイコン] 名前 ……… [⋯]
//          種類 · #ID · フォルダー
// 戻り値：⋯ の操作で選択が変わった（呼び出し側は描画をやめる）
bool ImGuiManager::DrawInspectorHeader()
{
    const EntityID entity = m_SelectedEntity;
    const size_t selectedCount = m_SelectedEntities.size();
    const float actionsWidth = ImGui::GetFrameHeight() * 1.4f;
    const char* typeName = "";
    bool selectionChanged = false;
    if (ImGui::BeginTable("InspectorHeader", 2, ImGuiTableFlags_None))
    {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, actionsWidth);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        typeName = DrawEntityTypeIcon(entity);
        ImGui::SameLine();
        if (m_RenamingEntity == entity)
        {
            DrawRenameInput(entity);
        }
        else
        {
            const bool prefab = GetPrefabRoot(entity) != g_kINVALID_ENTITY;
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  prefab ? EditorPreferences::PrefabColor() : EditorPreferences::TextColor());
            ImGui::TextUnformatted(GetEntityDisplayName(entity));
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && selectedCount <= 1 &&
                ComponentManager::HasComponent<NameComponent>(entity))
            {
                BeginRename(entity);
            }
            ImGui::SetItemTooltip("ダブルクリック / F2 で名前を変更");
        }
        ImGui::TableNextColumn();
        const std::string actionsLabel = std::string(EditorIcons::More()) + "##InspectorActions";
        if (ImGui::Button(actionsLabel.c_str(), ImVec2(-FLT_MIN, 0.0f)))
        {
            ImGui::OpenPopup("InspectorActions");
        }
        ImGui::SetItemTooltip("名前の変更・複製・プレハブとして保存・削除");
        selectionChanged = DrawInspectorActionsMenu();
        ImGui::EndTable();
    }
    if (selectionChanged)
    {
        return true;
    }

    // 2 行目：種類・ID・フォルダー（補助情報なので控えめに）
    std::string meta = std::string(typeName) + "  ·  #" + std::to_string(entity);
    if (ComponentManager::HasComponent<NameComponent>(entity))
    {
        const auto& folder = ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder;
        if (!folder.empty())
        {
            meta += "  ·  フォルダー: " + folder;
        }
    }
    ImGui::TextDisabled("%s", meta.c_str());

    // 複数選択：件数と、まとめて編集するときの約束（長い説明はツールチップへ）
    if (selectedCount > 1)
    {
        ImGui::TextColored(EditorPreferences::Accent(), "%zu 個を選択中", selectedCount);
        ImGui::SameLine();
        ImGui::TextDisabled("(?)");
        ImGui::SetItemTooltip("位置・回転・スケールは、最後に選んだオブジェクトを基準にまとめて変更します。\n"
                              "数値・チェック・色は、同じコンポーネントを持つすべてに同じ値を入れます。\n"
                              "ボタン・ファイル指定などの操作は、最後に選んだオブジェクトだけに働きます。");
        if (ImGui::TreeNode("選択中のオブジェクト"))
        {
            for (EntityID selected : m_SelectedEntities)
            {
                ImGui::BulletText("%s (#%u)", GetEntityDisplayName(selected), selected);
            }
            ImGui::TreePop();
        }
    }
    return false;
}

void ImGuiManager::DrawInspectorWindow()
{
    m_LiveMonitorDropTargets.clear();
    m_TimelineAnimationDropTargets.clear();
    SyncEntitySelection();
    ImGui::SetNextWindowSize(ImVec2(312.0f, 520.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("インスペクター", &m_ShowInspectorWindow))
    {
        ImGui::End();
        return;
    }

    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity))
    {
        EditorWidgets::g_InspectorFiltering = false;
        DrawInspectorEmptyState();
        ImGui::End();
        return;
    }

    // ---- 見出し：種類アイコン + 名前（ダブルクリック / F2 で変更）+ 操作メニュー（⋯）
    //  名前変更・複製・プレハブ化・削除は ⋯ にまとめ、プロパティ編集の流れの中に削除ボタンを置かない
    if (DrawInspectorHeader())
    {
        ImGui::End();
        return;
    }
    // 独自 QOL：保存時からの変更点（コンポーネント単位で戻せる）
    EditorQol::DrawDetailsChangeSummary(m_SelectedEntity);
    // UE の Keep Simulation Changes：再生中に変えた値を停止後も残す
    if (ProjectManager::IsPlaying())
    {
        bool keep = EditorQol::IsKeptOnStop(m_SelectedEntity);
        if (ImGui::Checkbox(EditorProps::RowLabel("停止後も変更を保持 (K)").c_str(), &keep))
        {
            EditorQol::ToggleKeepOnStop(m_SelectedEntity);
        }
        ImGui::SetItemTooltip("再生中に変えた位置や値を、停止したあとも残します（選択中のすべてに使うときは K）");
    }
    if (m_SelectedEntities.size() == 1 && ComponentManager::HasComponent<AnimationModelComponent>(m_SelectedEntity))
    {
        auto& animModel = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(m_SelectedEntity);
        const auto before = CaptureEntity(m_SelectedEntity);
        auto& correction = animModel.FaceCorrection;
        bool faceChanged = EditorProps::Checkbox("顔の角度補正", &correction.Enabled);
        if (correction.Enabled)
        {
            auto* model = ModelManager::GetAnimModel(animModel.ModelId);
            const auto names = model ? model->GetPreviewExpressionNames() : vector<string>{};
            if (names.empty())
            {
                ImGui::TextDisabled("このモデルには対応する補正モーフがありません。");
            }
            else
            {
                const bool valid = correction.Morph >= 0 && static_cast<size_t>(correction.Morph) < names.size();
                if (ImGui::BeginCombo(EditorProps::RowLabel("補正モーフ").c_str(), valid ? names[correction.Morph].c_str() : "選択"))
                {
                    for (int index = 0; index < static_cast<int>(names.size()); ++index)
                    {
                        ImGui::PushID(index);
                        if (ImGui::Selectable(names[index].c_str(), correction.Morph == index))
                        {
                            correction.Morph = index;
                            faceChanged = true;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                const char* directions[] = {"左右共通", "右側", "左側", "見上げ"};
                faceChanged |= ImGui::Combo(EditorProps::RowLabel("補正方向").c_str(), &correction.Direction, directions, IM_ARRAYSIZE(directions));
                faceChanged |= EditorProps::SliderFloat("補正開始角", &correction.StartAngle, 0.0f, 90.0f, "%.1f°");
                faceChanged |= EditorProps::SliderFloat("補正最大角", &correction.FullAngle, 0.0f, 90.0f, "%.1f°");
                faceChanged |= EditorProps::SliderFloat("補正強さ", &correction.Strength, 0.0f, 1.0f);
                faceChanged |= EditorProps::SliderFloat("補正カーブ", &correction.CurvePower, 0.25f, 4.0f, "%.2f");
                float weights[46]{};
                const float start = clamp(correction.StartAngle, 0.0f, 90.0f);
                const float end = max(clamp(correction.FullAngle, 0.0f, 90.0f), start + 0.01f);
                for (int i = 0; i < IM_ARRAYSIZE(weights); ++i)
                {
                    const float amount = clamp((2.0f * i - start) / (end - start), 0.0f, 1.0f);
                    weights[i] = powf(amount * amount * (3.0f - 2.0f * amount), correction.CurvePower) *
                                 correction.Strength;
                }
                ImGui::PlotLines("##FaceCorrectionCurve", weights, IM_ARRAYSIZE(weights), 0, "0° → 90°",
                                 0.0f, 1.0f, ImVec2(0.0f, 54.0f));
                faceChanged |= EditorProps::SliderFloat("モデル正面の角度", &correction.FrontYaw, -180.0f, 180.0f, "%.1f°");
                if (ImGui::BeginCombo(EditorProps::RowLabel("顔の基準位置").c_str(), correction.HeadBone.empty() ? "モデルの中心"
                                                                                : correction.HeadBone.c_str()))
                {
                    if (ImGui::Selectable("モデルの中心", correction.HeadBone.empty()))
                    {
                        correction.HeadBone.clear();
                        faceChanged = true;
                    }
                    for (const auto& bone : model->GetBoneNames())
                    {
                        if (ImGui::Selectable(bone.c_str(), correction.HeadBone == bone))
                        {
                            correction.HeadBone = bone;
                            faceChanged = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
        }
        if (faceChanged)
        {
            BeginUndoCapture(m_SelectedEntity, before);
        }
    }
    // #6 検索欄とカテゴリのタブ（このウィンドウの中だけ絞り込む。End の直前で戻す）
    EditorWidgets::DrawInspectorFilterBar();
    EditorWidgets::g_InspectorFiltering = true;
    struct FilteringScope // どの return でも絞り込みを戻す
    {
        ~FilteringScope()
        {
            EditorWidgets::g_InspectorFiltering = false;
            EditorQol::EndDetails();
        }
    } filteringScope;
    // ここから先の数値 / チェック / 色の項目に、既定値の印・右クリックのピン留め・複数選択の一括適用を付ける
    EditorQol::BeginDetails(m_SelectedEntity);
    ImGui::Separator();
    EditorQol::DrawPinnedSection(m_SelectedEntity);

    if (ImGui::BeginPopupContextWindow("InspectorEntityContext", ImGuiPopupFlags_MouseButtonRight))
    {
        if (ImGui::MenuItem("名前を変更", "F2", false,
                            m_SelectedEntities.size() == 1 &&
                                ComponentManager::HasComponent<NameComponent>(m_SelectedEntity)))
        {
            BeginRename(m_SelectedEntity);
        }
        if (ImGui::MenuItem("削除"))
        {
            DeleteSelectedEntity();
            ImGui::EndPopup();
            ImGui::End();
            return;
        }
        ImGui::EndPopup();
    }

    if (m_SelectedEntities.size() == 1 && DrawPrefabInspector())
    {
        ImGui::End();
        return;
    }
    DrawParentSelector();
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
        !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
    {
        DeleteSelectedEntity();
        ImGui::End();
        return;
    }
    if (ComponentManager::HasComponent<TransformComponent>(m_SelectedEntity) &&
        EditorWidgets::InspectorSection("トランスフォーム", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const auto before = ComponentManager::GetComponentUnchecked<TransformComponent>(m_SelectedEntity);
        auto transform = before;
        ImGui::TextDisabled("ワールド座標 / 最後に選択したオブジェクトが基準");
        float rotationDeg[3] = {transform.Rotation.x * kRadToDeg, transform.Rotation.y * kRadToDeg,
                                transform.Rotation.z * kRadToDeg};
        static const float kZero[3] = {0.0f, 0.0f, 0.0f};
        static const float kOne[3] = {1.0f, 1.0f, 1.0f};
        bool changed = DrawAxisFloat3("位置", transform.Position, 0.01f, 0.0f, 0.0f, kZero);
        if (DrawAxisFloat3("回転", rotationDeg, 0.1f, 0.0f, 0.0f, kZero))
        {
            transform.Rotation = {rotationDeg[0] * kDegToRad, rotationDeg[1] * kDegToRad, rotationDeg[2] * kDegToRad};
            changed = true;
        }
        changed |= DrawScaleAxisFloat3("スケール", transform.Scale, 0.01f, 0.001f, 1000000.0f, kOne);
        if (changed)
        {
            ApplySelectionTransform(before, transform);
        }
    }
    // 複数選択でも、最後に選んだオブジェクトのコンポーネントを表示する（UE と同じく共通の値をまとめて編集）

    if (ComponentManager::HasComponent<AABBComponent>(m_SelectedEntity) &&
        DrawRemovableComponentHeader(m_SelectedEntity, ComponentType::AABB, "AABB"))
    {
        auto& aabb = ComponentManager::GetComponentUnchecked<AABBComponent>(m_SelectedEntity);
        EntitySnapshot before = CaptureEntity(m_SelectedEntity);
        bool changed = false;
        changed |= EditorProps::Checkbox("デバッグ描画", &aabb.DrawDebug);
        changed |= EditorProps::DragFloat3("AABB中心", &aabb.Center.x, 0.01f);
        changed |= EditorProps::DragFloat3("AABBサイズ", &aabb.Extents.x, 0.01f, 0.001f, 100.0f);
        if (changed)
        {
            BeginUndoCapture(m_SelectedEntity, before);
        }
    }

    if (ComponentManager::HasComponent<LightComponent>(m_SelectedEntity))
    {
        DrawLightInspector(m_SelectedEntity);
    }
    DrawMaterialAssetSlots(m_SelectedEntity);
    DrawComponentInspector(m_SelectedEntity);

    if (ComponentManager::HasComponent<GeometryGraphComponent>(m_SelectedEntity) &&
        DrawRemovableComponentHeader(m_SelectedEntity, ComponentTypeTraits<GeometryGraphComponent>::value(), "Geometry Graph / ジオメトリグラフ"))
    {
        ImGui::PushID("GeometryGraph");
        GeometryNodeWindow::DrawInspector(m_SelectedEntity);
        ImGui::PopID();
    }

    const EntityID entity = m_SelectedEntity;
    const auto* mesh = ComponentManager::HasComponent<MeshComponent>(entity)
        ? &ComponentManager::GetComponentUnchecked<MeshComponent>(entity) : nullptr;
    const bool plane = mesh && mesh->PrimitiveType == static_cast<int>(ObjectType::PLANE);
    const auto chunkType = ComponentTypeTraits<PlaneChunkComponent>::value();
    if (ComponentManager::HasComponent<PlaneChunkComponent>(entity) &&
        DrawRemovableComponentHeader(entity, chunkType, "Terrain Chunks"))
    {
        const auto before = CaptureEntity(entity);
        auto& chunks = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(entity);
        bool changed = EditorProps::Checkbox("有効##PlaneChunks", &chunks.Enabled);
        if (chunks.Solid)
        {
            changed |= EditorProps::SliderInt("ソリッド解像度", &chunks.SolidResolution, 16, 128);
            changed |= EditorProps::DragFloat("幅・奥行き", &chunks.SolidSize, 0.1f, 0.01f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            changed |= EditorProps::DragFloat("起伏の高さ", &chunks.SolidHeight, 0.1f, 0.0f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            changed |= EditorProps::DragFloat("底面の深さ", &chunks.SolidDepth, 0.1f, 0.01f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            const auto status = ProceduralScene::SolidStatus(entity);
            if (!status.empty())
                ImGui::TextWrapped("%s", status.c_str());
        }
        else
        {
            changed |= EditorProps::SliderInt("XZ 表示半径", &chunks.Radius, 1, 3);
            ImGui::SetItemTooltip("元の Plane の幅と奥行きでカメラ周囲に並べます。各チャンクで UV を繰り返します。");
            changed |= EditorProps::Checkbox("自動 LOD##PlaneChunks", &chunks.AutoLod);
            ImGui::SetItemTooltip("カメラから遠いチャンクのディスプレイスメントを最大3段階で粗くします。");
            changed |= EditorProps::DragFloat("描画距離##PlaneChunks", &chunks.CullDistance, 10.0f, 0.0f, 1000000.0f, "%.0f");
            ImGui::SetItemTooltip("ワールド単位。0 でレンダラーの最大描画距離を使用します。");
            changed |= EditorProps::Checkbox("遠景タイル (2×2)##PlaneChunks", &chunks.FarTiles);
            ImGui::SetItemTooltip("変位付き Plane の外周を、4チャンク分を覆う低密度タイルで描画します。");
            changed |= EditorProps::SliderInt("頂点予算##PlaneChunks", &chunks.VertexBudgetMultiplier, 1,
                                       PlaneChunkComponent::MaxVertexBudgetMultiplier, "%d×");
            ImGui::SetItemTooltip("静的な高さ変位の頂点予算。分割数は高さマップの解像度と自動 LOD にも依存します。");
            changed |= EditorProps::SliderFloat("ピクセル法線##PlaneChunks", &chunks.PixelNormalStrength, 0.0f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("0 は頂点法線、1 は高さマップの勾配からピクセルごとに計算した法線です。");
        }
        if (changed)
        {
            BeginUndoCapture(entity, before);
        }
    }

    struct AddComponentEntry
    {
        const char* Name;
        ComponentType Type;
        bool Allowed = true;
    };
    const bool model = ComponentManager::HasComponent<StaticModelComponent>(entity) ||
                       ComponentManager::HasComponent<AnimationModelComponent>(entity);
    const bool solidHost = !model && (!mesh || (!mesh->VertexBuffer && !mesh->PrimitiveType)) &&
                           ComponentManager::HasComponent<TransformComponent>(entity) &&
                           !ComponentManager::HasComponent<ProceduralTerrainComponent>(entity);
    filesystem::path sourceMaterial;
    if ((!mesh || (!mesh->VertexBuffer && !mesh->PrimitiveType)) &&
        ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const filesystem::path path = filesystem::u8path(ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelPath);
        const auto stem = path.stem().wstring();
        const auto suffix = stem.rfind(L"_SolidTerrain");
        if (path.extension() == L".obj" && suffix != wstring::npos)
            sourceMaterial = path.parent_path() / (stem.substr(0, suffix) + L".material");
    }
    const AddComponentEntry options[] = {
        {"AABB / Bounds", ComponentType::AABB},
        {"Camera / カメラ", ComponentType::CAMERA},
        {"Geometry Graph / ジオメトリグラフ", ComponentTypeTraits<GeometryGraphComponent>::value()},
        {"Light / ライト", ComponentType::LIGHT},
        {"LOD Group", ComponentType::LOD, mesh || model},
        {"Material / マテリアル", ComponentType::MATERIAL},
        {"NaturalScience / 物質・環境", ComponentTypeTraits<Science::NaturalScienceComponent>::value(), true},
        {"Niagara / パーティクル", ComponentType::NIAGARA},
        {"Physics / 物理", ComponentType::PHYSICS},
        {!sourceMaterial.empty() ? "Solid Chunks / OBJ をライブソリッドに変換" :
            solidHost ? "Solid Chunks / ソリッドチャンク" : "Plane Chunks / 地形チャンク",
            chunkType, plane || solidHost || !sourceMaterial.empty()},
        {"Post Process / ポストプロセス", ComponentType::POST_PROCESS,
         ComponentManager::HasComponent<CameraComponent>(entity)},
        {"Procedural Motion / プロシージャルモーション", ComponentType::PROCEDURAL_MOTION},
        {"Sun / 太陽光", ComponentType::SUN},
        {"Timeline / タイムライン", ComponentType::TIMELINE},
        {"UNA Script / スクリプト", ComponentType::SCRIPT},
    };
    ImGui::Spacing();
    ImGui::Separator();
    const float buttonWidth = (std::min)(ImGui::GetContentRegionAvail().x, 220.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - buttonWidth) * 0.5f);
    static ImGuiTextFilter componentSearch;
    if (ImGui::Button("コンポーネントを追加", ImVec2(buttonWidth, 0)))
    {
        componentSearch.Clear();
        ImGui::OpenPopup("##AddInspectorComponent");
    }
    const float popupWidth = (std::min)(ImGui::GetWindowWidth(), 360.0f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(popupWidth, 0), ImVec2(popupWidth, 360));
    if (ImGui::BeginPopup("##AddInspectorComponent"))
    {
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        // 何を打てばよいか分かるよう、空欄に例を出す（ImGuiTextFilter::Draw はヒントを出せない）
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##ComponentSearch", "名前で絞り込む（例: ライト, Camera）", componentSearch.InputBuf,
                                     IM_ARRAYSIZE(componentSearch.InputBuf)))
        {
            componentSearch.Build();
        }
        ImGui::Separator();
        bool hasResult = false;
        for (const auto& option : options)
        {
            if (!componentSearch.PassFilter(option.Name) || ComponentManager::HasComponent(entity, option.Type))
            {
                continue;
            }
            hasResult = true;
            ImGui::BeginDisabled(!option.Allowed);
            if (ImGui::Selectable(option.Name))
            {
                PushUndoSnapshot(CaptureEntity(entity));
                ComponentManager::AddComponent(entity, option.Type);
                if (option.Type == chunkType && (solidHost || !sourceMaterial.empty()))
                {
                    auto& solid = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(entity);
                    solid.Solid = true;
                    if (!sourceMaterial.empty())
                    {
                        XMFLOAT3 center{}, extents{};
                        if (GetLocalAabb(entity, center, extents))
                        {
                            solid.SolidSize = (std::max)(0.01f, extents.x * 2);
                            solid.SolidDepth = (std::max)(0.01f, extents.y - center.y);
                            solid.SolidHeight = (std::max)(0.0f, center.y + extents.y);
                        }
                        ComponentManager::RemoveComponent(entity, ComponentTypeTraits<StaticModelComponent>::value());
                    }
                    if (!mesh)
                        ComponentManager::AddComponent(entity, ComponentType::MESH);
                }
                if (option.Type == ComponentType::AABB)
                {
                    auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                    GetLocalAabb(entity, bounds.Center, bounds.Extents);
                }
                if (option.Type == ComponentType::CAMERA)
                {
                    ComponentManager::GetComponentUnchecked<CameraComponent>(entity).IsGameCamera = true;
                }
                if (option.Type == ComponentType::SCRIPT)
                {
                    auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
                    ScriptSystem::EnsureCompiled(entity, script, true);
                }
                const bool needsMaterial =
                    option.Type == chunkType && !ComponentManager::HasComponent<MaterialComponent>(entity);
                if (needsMaterial)
                {
                    ComponentManager::AddComponent(entity, ComponentType::MATERIAL);
                }
                if (option.Type == ComponentType::MATERIAL || needsMaterial)
                {
                    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    material.TextureID = TextureManager::GetDefaultTextureIndex();
                    material.UseTexture = false;
                }
                if (option.Type == chunkType && !sourceMaterial.empty())
                {
                    const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    if (!MaterialManager::SlotHandle(material, 0))
                    {
                        std::error_code ec;
                        if (filesystem::is_regular_file(sourceMaterial, ec))
                        {
                            string error;
                            const auto handle = MaterialManager::Registry().Register(sourceMaterial, AssetType::Material, error);
                            if (handle)
                                MaterialManager::Assign(entity, 0, handle);
                        }
                    }
                    GpuSceneChanges::Notify(entity);
                }
                ImGui::CloseCurrentPopup();
                ImGui::EndDisabled();
                break;
            }
            ImGui::EndDisabled();
        }
        if (!hasResult)
        {
            ImGui::TextDisabled("追加できるコンポーネントが見つかりません。");
        }
        ImGui::EndPopup();
    }

    if (EditorWidgets::g_InspectorFilter.IsActive() || EditorWidgets::g_InspectorCategory != EditorWidgets::InspectorCategory::All)
    {
        ImGui::TextDisabled("絞り込み中：一部のセクションを隠しています");
    }
    ImGui::End();
}

void ImGuiManager::DrawLegacyMaterialEditorWindow()
{
    ImGui::SetNextWindowSize(ImVec2(380.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("マテリアルエディター", &m_ShowMaterialEditorWindow))
    {
        ImGui::End();
        return;
    }

    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity))
    {
        ImGui::TextUnformatted("マテリアルを持つオブジェクトを選択してください");
        ImGui::End();
        return;
    }

    ImGui::Text("選択中: %s", GetEntityDisplayName(m_SelectedEntity));
    ImGui::Separator();

    if (!ComponentManager::HasComponent<MaterialComponent>(m_SelectedEntity))
    {
        ImGui::TextUnformatted("選択中のオブジェクトにマテリアルがありません");
        ImGui::End();
        return;
    }

    DrawMaterialInspector(m_SelectedEntity);
    ImGui::End();
}

// テクスチャのパス入力（UTF-8）。エクスプローラーからパスを貼り付けて Enter で確定。
static bool DrawLiveToonPathInput(const char* label, string& path, bool showLoadError = true)
{
    // 入力中の文字列はフレームをまたいで保持し、編集中でないときだけパスから同期する。
    static std::unordered_map<ImGuiID, std::array<char, 512>> buffers;
    auto& buffer = buffers[ImGui::GetID(label)];
    bool changed = false;
    const bool committed =
        ImGui::InputText(label, buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (!ImGui::IsItemActive() && !committed)
    {
        strncpy_s(buffer.data(), buffer.size(), path.c_str(), _TRUNCATE);
    }
    if (committed)
    {
        string value = buffer.data();
        // 「パスのコピー」で付く引用符を外す
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        {
            value = value.substr(1, value.size() - 2);
        }
        path = value;
        changed = true;
    }
    if (!path.empty())
    {
        ImGui::SameLine();
        ImGui::PushID(label);
        if (ImGui::SmallButton("×"))
        {
            path.clear();
            changed = true;
        }
        ImGui::PopID();
        if (showLoadError && LiveToonTextures::ResolveDescriptor(path) < 0)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "読み込めません: %s", path.c_str());
        }
    }
    return changed;
}

enum class LiveToonRampKind
{
    Shadow,
    PackedShadow,
    LightResponse,
    PartLightResponse,
    ViewAngle,
};

struct LiveToonRampPalette
{
    std::array<std::array<ImVec4, 3>, 4> Colors{};
    float Midpoint = 0.5f;
    string Error;

    void Reset(LiveToonRampKind kind)
    {
        Midpoint = 0.5f;
        Error.clear();
        const bool viewAngle = kind == LiveToonRampKind::ViewAngle;
        const bool shadow = kind == LiveToonRampKind::Shadow || kind == LiveToonRampKind::PackedShadow;
        for (auto& row : Colors)
        {
            row = {ImVec4(0.5f, 0.5f, 0.5f, 0.0f), ImVec4(0.5f, 0.5f, 0.5f, shadow ? 0.5f : 0.0f),
                   ImVec4(1.0f, 1.0f, 1.0f, shadow ? 1.0f : 0.0f)};
            if (viewAngle)
            {
                row[2] = ImVec4(0.42f, 0.37f, 0.36f, 1.0f);
            }
        }
    }
};

static bool DrawLiveToonRampInput(const char* label, string& path, LiveToonRampKind kind,
                                 const filesystem::path& assetRoot)
{
    ImGui::PushID(label);
    const float inputWidth = ImGui::CalcItemWidth();
    const bool open = ImGui::SmallButton("ランプ作成");
    const float buttonWidth = ImGui::GetItemRectSize().x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(inputWidth - buttonWidth, ImGui::GetFontSize() * 3.0f));
    bool changed = DrawLiveToonPathInput(label, path, false);
    if (!path.empty() && LiveToonTextures::ResolveDescriptor(path) < 0)
    {
        ImGui::TextWrapped("読み込めません: %s", path.c_str());
    }

    static LiveToonRampPalette palette;
    if (open)
    {
        palette.Reset(kind);
        ImGui::OpenPopup("ランプパレット");
    }
    if (ImGui::BeginPopup("ランプパレット"))
    {
        const bool packed = kind == LiveToonRampKind::PackedShadow;
        const bool lightResponse = kind == LiveToonRampKind::LightResponse ||
                                   kind == LiveToonRampKind::PartLightResponse;
        const bool editAlpha = packed || lightResponse;
        const bool viewAngle = kind == LiveToonRampKind::ViewAngle;
        const char* const* rowNames = nullptr;
        const char* shadowRows[] = {"肌", "肌以外"};
        const char* responseRows[] = {"髪", "衣装", "肌", "汎用トゥーン"};
        int rowCount = 1;
        if (kind == LiveToonRampKind::Shadow)
        {
            rowCount = 2;
            rowNames = shadowRows;
        }
        if (kind == LiveToonRampKind::PartLightResponse)
        {
            rowCount = 4;
            rowNames = responseRows;
        }
        ImGui::TextUnformatted(viewAngle ? "正面 → 輪郭" : (lightResponse ? "弱い反射 → 強い反射" : "影 → 光"));
        if (editAlpha)
        {
            ImGui::TextUnformatted(packed ? "α は肌以外の影から光への補間" : "α は拡散光への加算割合");
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
        EditorProps::SliderFloat("中間色の位置", &palette.Midpoint, 0.05f, 0.95f, "%.2f");
        const char* stopNames[] = {"左端", "中間", "右端"};
        for (int row = 0; row < rowCount; ++row)
        {
            ImGui::PushID(row);
            if (rowNames)
            {
                ImGui::SeparatorText(rowNames[row]);
            }
            auto& colors = palette.Colors[row];
            for (int stop = 0; stop < 3; ++stop)
            {
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
                EditorProps::ColorEdit4(stopNames[stop], &colors[stop].x,
                                  ImGuiColorEditFlags_Float | (editAlpha ? 0 : ImGuiColorEditFlags_NoAlpha));
            }
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
            const float height = ImGui::GetFrameHeight();
            const float middle = start.x + width * palette.Midpoint;
            const float end = start.x + width;
            const ImU32 left = ImGui::GetColorU32(ImVec4(colors[0].x, colors[0].y, colors[0].z, 1.0f));
            const ImU32 center = ImGui::GetColorU32(ImVec4(colors[1].x, colors[1].y, colors[1].z, 1.0f));
            const ImU32 right = ImGui::GetColorU32(ImVec4(colors[2].x, colors[2].y, colors[2].z, 1.0f));
            auto* drawList = ImGui::GetWindowDrawList();
            drawList->AddRectFilledMultiColor(start, ImVec2(middle, start.y + height), left, center, center, left);
            drawList->AddRectFilledMultiColor(ImVec2(middle, start.y), ImVec2(end, start.y + height),
                                              center, right, right, center);
            ImGui::Dummy(ImVec2(width, height));
            ImGui::PopID();
        }
        if (ImGui::Button("PNGを保存して登録"))
        {
            ProcStudio::Image image;
            image.Width = 256;
            constexpr int rowHeight = 16;
            image.Height = rowCount * rowHeight;
            image.Pixels.resize(static_cast<size_t>(image.Width) * image.Height);
            for (int y = 0; y < image.Height; ++y)
            {
                const auto& colors = palette.Colors[y / rowHeight];
                for (int x = 0; x < image.Width; ++x)
                {
                    const float u = static_cast<float>(x) / (image.Width - 1);
                    const bool left = u < palette.Midpoint;
                    const float t = left ? u / palette.Midpoint : (u - palette.Midpoint) / (1.0f - palette.Midpoint);
                    const ImVec4& a = colors[left ? 0 : 1];
                    const ImVec4& b = colors[left ? 1 : 2];
                    image.Pixels[static_cast<size_t>(y) * image.Width + x] = {
                        std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t),
                        editAlpha ? std::lerp(a.w, b.w, t) : 1.0f};
                }
            }
            const filesystem::path directory = assetRoot / "texture" / "LiveToonRamps";
            std::error_code error;
            filesystem::create_directories(directory, error);
            GUID guid{};
            wchar_t name[40]{};
            if (error || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, name, ARRAYSIZE(name)))
            {
                palette.Error = "ランプの保存先を作成できません";
            }
            else
            {
                const filesystem::path output = directory / (wstring(L"ramp_") + name + L".png");
                if (ProceduralIO::SaveImageFile(output, image, ProceduralIO::Encoding::Linear, palette.Error))
                {
                    const filesystem::path relative = filesystem::relative(output, error);
                    const string candidate = ProceduralIO::ToUtf8(error ? output : relative);
                    if (LiveToonTextures::ResolveHeapOffset(candidate) != UINT32_MAX)
                    {
                        path = candidate;
                        changed = true;
                        ImGui::CloseCurrentPopup();
                    }
                    else
                    {
                        palette.Error = "PNGは保存されましたが、ランプを登録できません";
                    }
                }
            }
        }
        if (!palette.Error.empty())
        {
            ImGui::TextWrapped("%s", palette.Error.c_str());
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

// ライブ用トゥーンスタイル（シーン全体）。Forward / Deferred 共通で LightParams に入る。
static void DrawLiveToonStyleControls(const filesystem::path& assetRoot)
{
    auto& s = LiveToonStyle::Get();
    ImGui::TextWrapped("学マスのライブ風シェーディング（シーン全体）。トゥーン系クラス（髪・服・肌・トゥーン）に適用されます。");
    EditorProps::SliderFloat("ライブスタイル適用", &s.Blend, 0.0f, 1.0f);
    ImGui::SeparatorText("メインライト（平行光源）");
    EditorProps::ColorEdit3("影の乗算色", &s.ShadowTint.x, ImGuiColorEditFlags_Float);
    EditorProps::SliderFloat("乗算色の効き", &s.ShadowTintStrength, 0.0f, 1.0f);
    EditorProps::SliderFloat("肌の血色", &s.SkinWarmth, 0.0f, 1.0f);
    EditorProps::SliderFloat("落ち影の濃さ", &s.CastShadowDensity, 0.0f, 1.0f);
    ImGui::SeparatorText("加算ライト（点 / スポット / 矩形）");
    EditorProps::SliderFloat("回り込み", &s.AdditiveSoftness, 0.0f, 1.0f);
    EditorProps::SliderFloat("加算ライト強度", &s.AdditiveGain, 0.0f, 3.0f);
    EditorProps::SliderFloat("加算ライトのハイライト", &s.LocalSpecular, 0.0f, 2.0f);
    EditorProps::SliderFloat("主光源の裏側への補助光", &s.BacklightDiffuse, 0.0f, 1.0f);
    ImGui::SeparatorText("リム（学マス風）");
    EditorProps::SliderFloat("輪郭リム（画面空間）", &s.ScreenRim, 0.0f, 4.0f);
    ImGui::SetItemTooltip("深度の段差から輪郭を見つけ、ライトのある側に一定幅のリムを乗せます。\n"
                          "ステージの色ライトがそのまま輪郭に乗ります（Deferred のみ。Forward は法線リムで代用）。");
    EditorProps::SliderFloat("輪郭リムの幅 (m)", &s.ScreenRimWidth, 0.001f, 0.05f, "%.3f");
    EditorProps::SliderFloat("輪郭とみなす深度差 (m)", &s.ScreenRimDepth, 0.01f, 1.0f, "%.2f");
    EditorProps::SliderFloat("リムの彩度", &s.RimSaturation, 0.0f, 2.0f);
    EditorProps::SliderFloat("ソフトリム（法線）", &s.RimSoft, 0.0f, 2.0f);
    EditorProps::SliderFloat("ハードリム（法線）", &s.RimHard, 0.0f, 2.0f);
    EditorProps::SliderFloat("リム幅（法線）", &s.RimWidth, 0.02f, 1.0f);
    EditorProps::SliderFloat("リムのライト色", &s.RimLightTint, 0.0f, 1.0f);
    ImGui::SeparatorText("目");
    EditorProps::SliderFloat("目のライト応答", &s.EyeLightResponse, 0.0f, 2.0f);
    ImGui::SetItemTooltip("目はライトの色と明るさだけを拾い、影（落ち影・陰影・AO）は付けません。");
    EditorProps::SliderFloat("暗所のハイライト発光", &s.EyeGlow, 0.0f, 4.0f);
    EditorProps::SliderFloat("発光し始める明るさ", &s.EyeGlowThreshold, 0.01f, 5.0f, "%.2f");
    ImGui::SetItemTooltip("目に当たるライトの輝度がこれ以下になると、ハイライトが発光し始めます（暗いほど強く）。");
    EditorProps::SliderFloat("瞳の発光", &s.EyeIrisGlow, 0.0f, 1.0f);
    ImGui::SeparatorText("スペキュラ");
    EditorProps::SliderFloat("ランプスペキュラ", &s.RampSpecular, 0.0f, 2.0f);
    EditorProps::SliderFloat("天使の輪（髪）", &s.HairAngelRing, 0.0f, 2.0f);
    EditorProps::SliderFloat("環境スペキュラ", &s.EnvSpecular, 0.0f, 2.0f);
    EditorProps::SliderFloat("環境反射のぼかし", &s.EnvironmentRoughness, 0.0f, 1.0f);
    ImGui::SeparatorText("陰影ランプ（シーン全体）");
    EditorProps::Checkbox("RGB / α 形式", &s.PackedShadowRamp);
    ImGui::TextWrapped(s.PackedShadowRamp ? "RGB は肌の乗算色、α は肌以外の影色から明色への補間。"
                                        : "上段は肌、下段は肌以外。横軸は影から光への遷移。");
    DrawLiveToonRampInput("陰影ランプ画像", s.ShadowRampPath,
                         s.PackedShadowRamp ? LiveToonRampKind::PackedShadow : LiveToonRampKind::Shadow, assetRoot);
    EditorProps::SliderFloat("陰影ランプの強さ", &s.ShadowRampStrength, 0.0f, 1.0f);
    ImGui::SeparatorText("ライト応答の質感ランプ");
    EditorProps::Checkbox("質感ランプを部位別に使う", &s.SpecularRampByPart);
    DrawLiveToonRampInput("質感ランプ画像", s.SpecularRampPath,
                         s.SpecularRampByPart ? LiveToonRampKind::PartLightResponse : LiveToonRampKind::LightResponse,
                         assetRoot);
    if (s.SpecularRampByPart)
    {
        ImGui::TextWrapped("画像を縦に4等分し、上から髪・衣装・肌・汎用トゥーンを配置します。");
    }
    EditorProps::SliderInt("質感ランプの行数", &s.SpecularRampRowCount, 1, 16);
    ImGui::SetItemTooltip("マテリアルで「質感ランプの行」を指定したときの縦の分割数（学マスは 6 行）。");
    ImGui::TextWrapped("横軸はハイライトの応答。α でスペキュラの乗算から拡散光への加算に切り替えます。");
    ImGui::TextDisabled("強さは「ランプスペキュラ」で調整します。");
    if (ImGui::Button("ライブスタイルを標準値に戻す"))
    {
        LiveToonStyle::Reset();
    }
}

void ImGuiManager::DrawRimSettingsWindow()
{
    ImGui::SetNextWindowSize(ImVec2(420.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("リム設定", &m_ShowRimSettingsWindow))
    {
        ImGui::End();
        return;
    }

    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity) ||
        !ComponentManager::HasComponent<MaterialComponent>(m_SelectedEntity))
    {
        ImGui::TextUnformatted("リムを設定するマテリアル付きオブジェクトを選択してください");
        ImGui::Separator();
        DrawLiveToonStyleControls(m_AssetRoot);
        ImGui::End();
        return;
    }

    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(m_SelectedEntity);
    EntitySnapshot before = CaptureEntity(m_SelectedEntity);
    bool changed = false;

    ImGui::Text("選択中: %s", GetEntityDisplayName(m_SelectedEntity));
    ImGui::Separator();

    if (ImGui::BeginTabBar("RimSettingsTabs"))
    {
        if (ImGui::BeginTabItem("全体"))
        {
            changed |= EditorProps::SliderFloat("リム強度", &material.RimStrength, 0.0f, 3.0f);
            changed |= EditorProps::SliderFloat("リムしきい値", &material.RimThreshold, 0.0f, 1.0f);
            changed |= EditorProps::SliderFloat("リムぼかし", &material.RimSoftness, 0.001f, 0.50f, "%.3f");
            changed |= EditorProps::SliderFloat("リムカーブ", &material.RimPower, 0.05f, 6.0f, "%.2f");
            changed |= EditorProps::ColorEdit3("リム色", &material.RimColor.x, ImGuiColorEditFlags_Float);
            changed |= EditorProps::SliderFloat("ベース色混合", &material.RimAlbedoBlend, 0.0f, 1.0f);
            changed |= EditorProps::SliderFloat("ライト色混合", &material.RimLightBlend, 0.0f, 1.0f);
            if (ImGui::Button("リムを標準値に戻す"))
            {
                material.RimStrength = 0.45f;
                material.RimThreshold = 0.70f;
                material.RimSoftness = 0.055f;
                material.RimPower = 1.0f;
                material.RimColor = {0.38f, 0.48f, 0.80f};
                material.RimAlbedoBlend = 0.20f;
                material.RimLightBlend = 0.35f;
                changed = true;
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("部位別"))
        {
            const char* partNames[] = {"透明",
                                       "髪",
                                       "服",
                                       "肌",
                                       "トゥーン",
                                       "影",
                                       "メタリック",
                                       "セルフシャドウ",
                                       "ライティング",
                                       "目",
                                       "非ライティング",
                                       "PBR",
                                       "BRDF",
                                       "BTDF",
                                       "BSDF"};
            const int partValues[] = {
                static_cast<int>(ShaderClass::Transparent), static_cast<int>(ShaderClass::Hair),
                static_cast<int>(ShaderClass::Cloth),       static_cast<int>(ShaderClass::Skin),
                static_cast<int>(ShaderClass::Toon),        static_cast<int>(ShaderClass::Shadow),
                static_cast<int>(ShaderClass::Metallic),    static_cast<int>(ShaderClass::SelfShadow),
                static_cast<int>(ShaderClass::Lit),         static_cast<int>(ShaderClass::Eye),
                static_cast<int>(ShaderClass::Unlit),       static_cast<int>(ShaderClass::PBR),
                static_cast<int>(ShaderClass::BRDF),        static_cast<int>(ShaderClass::BTDF),
                static_cast<int>(ShaderClass::BSDF),
            };

            for (int i = 0; i < IM_ARRAYSIZE(partValues); ++i)
            {
                const int part = partValues[i];
                if (part < 0 || part >= kMaterialPartParamCount)
                {
                    continue;
                }

                ImGui::PushID(part);
                if (ImGui::TreeNode(partNames[i]))
                {
                    auto& params = material.PartParams[part];
                    changed |= EditorProps::SliderFloat("リム強度", &params.RimStrength, 0.0f, 3.0f);
                    changed |= EditorProps::SliderFloat("リムしきい値", &params.RimThreshold, 0.0f, 1.0f);
                    changed |= EditorProps::SliderFloat("リムぼかし", &params.RimSoftness, 0.001f, 0.50f, "%.3f");
                    changed |= EditorProps::SliderFloat("リムカーブ", &params.RimPower, 0.05f, 6.0f, "%.2f");
                    changed |= EditorProps::ColorEdit3("リム色", &params.RimColor.x, ImGuiColorEditFlags_Float);
                    changed |= EditorProps::SliderFloat("ベース色混合", &params.RimAlbedoBlend, 0.0f, 1.0f);
                    changed |= EditorProps::SliderFloat("ライト色混合", &params.RimLightBlend, 0.0f, 1.0f);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("ライブトゥーン"))
        {
            DrawLiveToonStyleControls(m_AssetRoot);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    if (changed)
    {
        BeginUndoCapture(m_SelectedEntity, before);
    }
    ImGui::End();
}

void ImGuiManager::DrawMaterialInspector(EntityID entity)
{
    if (ComponentManager::HasComponent<MaterialComponent>(entity) &&
        !ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).MaterialSlots.empty())
    {
        ImGui::TextWrapped("共有マテリアルはMaterials欄からアセットを開いて編集してください。");
        return;
    }

    if (!ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        return;
    }

    if (!EditorWidgets::InspectorSection("マテリアル", ImGuiTreeNodeFlags_DefaultOpen))
    {
        return;
    }

    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    EntitySnapshot before = CaptureEntity(entity);
    bool changed = false;

    const char* shaderModes[] = {"自動", "手動"};
    int shaderClassMode = static_cast<int>(material.ShaderClassMode);
    if (ImGui::Combo(EditorProps::RowLabel("シェーダークラスモード").c_str(), &shaderClassMode, shaderModes, IM_ARRAYSIZE(shaderModes)))
    {
        material.ShaderClassMode = static_cast<MaterialMode>(shaderClassMode);
        changed = true;
    }
    const bool isManualMode = material.ShaderClassMode == MaterialMode::Manual;

    const char* shaderClasses[] = {"Transparent", "Hair", "Cloth", "Skin", "Toon", "Unlit", "Metallic",
                                   "Lit",         "Eye",  "PBR",   "BRDF", "BTDF", "BSDF"};
    const int shaderClassValues[] = {static_cast<int>(ShaderClass::Transparent), static_cast<int>(ShaderClass::Hair),
                                     static_cast<int>(ShaderClass::Cloth),       static_cast<int>(ShaderClass::Skin),
                                     static_cast<int>(ShaderClass::Toon),        static_cast<int>(ShaderClass::Unlit),
                                     static_cast<int>(ShaderClass::Metallic),    static_cast<int>(ShaderClass::Lit),
                                     static_cast<int>(ShaderClass::Eye),         static_cast<int>(ShaderClass::PBR),
                                     static_cast<int>(ShaderClass::BRDF),        static_cast<int>(ShaderClass::BTDF),
                                     static_cast<int>(ShaderClass::BSDF)};
    int shaderClassIndex = 5;
    for (int idx = 0; idx < IM_ARRAYSIZE(shaderClassValues); ++idx)
    {
        if (static_cast<int>(material.ShaderClass) == shaderClassValues[idx])
        {
            shaderClassIndex = idx;
            break;
        }
    }
    if (isManualMode)
    {
        if (ImGui::Combo(EditorProps::RowLabel("シェーダークラス").c_str(), &shaderClassIndex, shaderClasses, IM_ARRAYSIZE(shaderClasses)))
        {
            const ShaderClass newShaderClass = static_cast<ShaderClass>(shaderClassValues[shaderClassIndex]);
            material.ShaderClass = newShaderClass;
            if (material.Alpha >= 0.999f)
            {
                if (newShaderClass == ShaderClass::BTDF)
                {
                    material.Alpha = 0.45f;
                }
                else if (newShaderClass == ShaderClass::BSDF)
                {
                    material.Alpha = 0.65f;
                }
                else if (newShaderClass == ShaderClass::Transparent)
                {
                    material.Alpha = 0.5f;
                }
            }
            changed = true;
        }
        changed |= EditorProps::SliderFloat("Metallic", &material.Metallic, 0.0f, 1.0f);
        changed |= EditorProps::SliderFloat("Roughness", &material.Roughness, 0.0f, 1.0f);
        changed |= EditorProps::SliderFloat("Fresnel", &material.Fresnel, 0.0f, 1.0f);
    }
    changed |= EditorProps::SliderFloat("Alpha", &material.Alpha, 0.0f, 1.0f);
    int shadowMode = static_cast<int>(material.ShadowMode);
    if (ImGui::Combo(EditorProps::RowLabel("Shadow Mode").c_str(), &shadowMode, "None\0Opaque\0AlphaTest\0Transmittance\0Auto\0"))
    {
        material.ShadowMode = static_cast<MaterialShadowMode>(shadowMode);
        changed = true;
    }
    if (material.ShadowMode == MaterialShadowMode::AlphaTest)
    {
        changed |= EditorProps::SliderFloat("Shadow Cutoff", &material.ShadowCutoff, 0.0f, 1.0f);
    }
    const bool opticsChanged =
        MaterialOpticsUI::Draw(material.IOR, material.Transmission, material.Roughness, material.TransmissionRoughness,
                               material.Thickness, &material.AbsorptionCoefficient.x);
    changed |= opticsChanged;
    if (opticsChanged)
    {
        const float ratio = (material.IOR - 1.0f) / (material.IOR + 1.0f);
        material.Fresnel = ratio * ratio;
    }
    if (opticsChanged && material.Transmission > 0.0f)
    {
        material.IsTransparent = true;
        material.AssetSurface = MaterialSurface::Transparent;
        material.AssetDepthWrite = false;
        material.ShaderClassMode = MaterialMode::Manual;
        material.ShaderClass = ShaderClass::PBR;
    }

    ImGui::SeparatorText("セクション");
    const char* outlineModes[] = {"押し出し", "TEO", "MIX"};
    int outlineMode = static_cast<int>(material.ToonOutlineRenderMode);
    if (ImGui::Combo(EditorProps::RowLabel("アウトラインモード").c_str(), &outlineMode, outlineModes, IM_ARRAYSIZE(outlineModes)))
    {
        material.ToonOutlineRenderMode = static_cast<ToonOutlineMode>(outlineMode);
        changed = true;
    }
    const char* teoModes[] = {"バランス", "境界", "ハードエッジ", "クリーン"};
    int teoMode = static_cast<int>(material.ToonTeoRenderMode);
    if (ImGui::Combo(EditorProps::RowLabel("TEOモード").c_str(), &teoMode, teoModes, IM_ARRAYSIZE(teoModes)))
    {
        material.ToonTeoRenderMode = static_cast<ToonTeoMode>(teoMode);
        changed = true;
    }
    const char* outlineWidthModes[] = {"ワールド単位", "スクリーンピクセル"};
    int outlineWidthMode = static_cast<int>(material.ToonOutlineWidthModeSetting);
    if (ImGui::Combo(EditorProps::RowLabel("幅モード").c_str(), &outlineWidthMode, outlineWidthModes, IM_ARRAYSIZE(outlineWidthModes)))
    {
        material.ToonOutlineWidthModeSetting = static_cast<ToonOutlineWidthMode>(outlineWidthMode);
        changed = true;
    }
    changed |= EditorProps::ColorEdit3("アウトライン色", &material.ToonOutlineColor.x, ImGuiColorEditFlags_Float);
    changed |= EditorProps::SliderFloat("アウトライン幅", &material.ToonOutlineWidth, 0.0f, 0.20f);
    changed |= EditorProps::SliderFloat("スクリーン幅px", &material.ToonOutlineScreenWidth, 0.0f, 24.0f, "%.1f");
    changed |= EditorProps::SliderFloat("TEO幅スケール", &material.ToonOutlineTeoWidthScale, 0.0f, 3.0f);

    if (IsModelMaterialEntity(entity))
    {
        ImGui::SeparatorText("メカクレ（前髪越しの目）");
        changed |= EditorProps::Checkbox("メカクレ有効", &material.MekakureEnabled);
        ImGui::BeginDisabled(!material.MekakureEnabled);
        // 透け具合〜フェードはパーツ別のみ。古いシーンの共通設定は初回表示時に各パーツへ移す
        for (MekakurePartParams& part : material.MekakureParts)
        {
            if (!part.Initialized)
            {
                part.Opacity = material.MekakureOpacity;
                part.Depth = material.MekakureDepth;
                part.FadeStart = material.MekakureFadeStart;
                part.FadeEnd = material.MekakureFadeEnd;
                part.Initialized = true;
                changed = true;
            }
        }

        // ---- パーツ別 ----
        struct PartItem
        {
            const char* Label;
            uint32_t Bit; // 0 = 対象マスクのビットなし（追加対象名）
        };
        static_assert(MekakurePart_Count == 6, "PartItem と MekakurePart の並びを合わせる");
        const PartItem partItems[MekakurePart_Count] = {{"目", MeshSemantic_Eye},
                                                        {"目ハイライト", MeshSemantic_EyeHighlight},
                                                        {"眉", MeshSemantic_Brow},
                                                        {"まつ毛", MeshSemantic_Lash},
                                                        {"顔", MeshSemantic_Face},
                                                        {"追加対象名", 0u}};
        ImGui::SeparatorText("パーツ別");
        for (int i = 0; i < MekakurePart_Count; ++i)
        {
            const PartItem& item = partItems[i];
            MekakurePartParams& part = material.MekakureParts[i];
            ImGui::PushID(i);
            if (item.Bit != 0)
            {
                bool on = (static_cast<uint32_t>(material.MekakureTargetMask) & item.Bit) != 0;
                if (EditorProps::Checkbox("##target", &on))
                {
                    uint32_t mask = static_cast<uint32_t>(material.MekakureTargetMask);
                    mask = on ? (mask | item.Bit) : (mask & ~item.Bit);
                    material.MekakureTargetMask = static_cast<int>(mask);
                    changed = true;
                }
                ImGui::SetItemTooltip("このパーツを透過の対象にする");
                ImGui::SameLine();
            }
            const bool open = ImGui::TreeNodeEx(item.Label, ImGuiTreeNodeFlags_SpanAvailWidth, "%s  透け %.2f",
                                                item.Label, part.Opacity);
            if (open)
            {
                changed |= EditorProps::SliderFloat("透け具合", &part.Opacity, 0.0f, 1.0f);
                changed |= EditorProps::SliderFloat("透過する奥行き", &part.Depth, 0.0f, 0.5f, "%.3f");
                ImGui::SetItemTooltip("目の手前この距離（ワールド単位）以内の遮蔽物だけ透けます。後頭部越しには透けません。");
                changed |= EditorProps::SliderFloat("フェード開始 N・V", &part.FadeStart, 0.0f, 1.0f);
                changed |= EditorProps::SliderFloat("フェード終了 N・V", &part.FadeEnd, -1.0f, 1.0f);
                changed |= EditorProps::SliderFloat("マスクの効き", &part.MaskStrength, 0.0f, 1.0f);
                ImGui::SetItemTooltip("共通の「マスクの効き」に乗算（透過マスクが「なし」のときは無効）");
                changed |= EditorProps::Checkbox("皮膚で隠す", &part.SkinOcclusion);
                ImGui::SetItemTooltip("目より手前にある瞼・頬などの皮膚越しには透かさない");
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        char includeBuffer[256]{};
        char excludeBuffer[256]{};
        strncpy_s(includeBuffer, material.MekakureIncludeNames.c_str(), _TRUNCATE);
        strncpy_s(excludeBuffer, material.MekakureExcludeNames.c_str(), _TRUNCATE);
        if (ImGui::InputText(EditorProps::RowLabel("追加対象名").c_str(), includeBuffer, IM_ARRAYSIZE(includeBuffer)))
        {
            material.MekakureIncludeNames = includeBuffer;
            changed = true;
        }
        ImGui::SetItemTooltip("メッシュ名 / マテリアル名の部分一致。カンマ区切り（例: eye_L, 瞳）");
        if (ImGui::InputText(EditorProps::RowLabel("除外名").c_str(), excludeBuffer, IM_ARRAYSIZE(excludeBuffer)))
        {
            material.MekakureExcludeNames = excludeBuffer;
            changed = true;
        }
        const char* maskSources[] = {"なし（奥行きだけで判定）", "髪テクスチャのアルファ", "専用マスク画像（R）"};
        changed |= ImGui::Combo(EditorProps::RowLabel("透過マスク").c_str(), &material.MekakureMaskSource, maskSources, IM_ARRAYSIZE(maskSources));
        ImGui::SetItemTooltip("前髪のどこから・どれだけ目を透かすか。白 = 透かす、黒 = 透かさない（髪の UV 空間）。");
        if (material.MekakureMaskSource == 2)
        {
            changed |= DrawLiveToonPathInput("マスク画像", material.MekakureMaskPath);
        }
        if (material.MekakureMaskSource != 0)
        {
            changed |= EditorProps::SliderFloat("マスクの効き", &material.MekakureMaskStrength, 0.0f, 1.0f);
            changed |= EditorProps::Checkbox("マスク反転", &material.MekakureMaskInvert);
        }
        if (ImGui::TreeNode("対象メッシュの確認"))
        {
            auto listMesh = [&](const string& meshName, const string& materialName, const string& key, uint32_t flags) {
                const bool excluded = !material.MekakureExcludeNames.empty() &&
                                      MeshSemanticKeyMatchesFilter(key, material.MekakureExcludeNames);
                const bool target = !excluded && ((flags & static_cast<uint32_t>(material.MekakureTargetMask)) != 0 ||
                                                  (!material.MekakureIncludeNames.empty() &&
                                                   MeshSemanticKeyMatchesFilter(key, material.MekakureIncludeNames)));
                if (!target)
                {
                    return;
                }
                static const char* const partNames[MekakurePart_Count] = {"目",   "目ハイライト", "眉",
                                                                         "まつ毛", "顔",          "追加対象名"};
                const int part = ResolveMekakurePartIndex(flags, static_cast<uint32_t>(material.MekakureTargetMask));
                ImGui::BulletText("%s / %s  [%s]", meshName.c_str(), materialName.c_str(), partNames[part]);
            };
            if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
            {
                const auto& component = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
                if (auto* model = component.ModelId >= 0 ? ModelManager::GetAnimModel(component.ModelId) : nullptr)
                {
                    for (UINT m = 0; m < model->GetMeshCount(); ++m)
                    {
                        const auto& mesh = model->GetMeshData(m);
                        listMesh(mesh.MeshName, mesh.MaterialName, mesh.SemanticKey, mesh.SemanticFlags);
                    }
                }
            }
            else if (ComponentManager::HasComponent<StaticModelComponent>(entity))
            {
                const auto& component = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
                if (auto* model = component.ModelId >= 0 ? ModelManager::GetStaticModel(component.ModelId) : nullptr)
                {
                    for (UINT m = 0; m < model->GetMeshCount(); ++m)
                    {
                        const auto& mesh = model->GetMeshData(m);
                        listMesh(mesh.MeshName, mesh.MaterialName, mesh.SemanticKey, mesh.SemanticFlags);
                    }
                }
            }
            ImGui::TreePop();
        }
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("ライブトゥーンのテクスチャ");
    ImGui::TextWrapped("トゥーン系クラス（髪・服・肌・トゥーン）に適用。パスを貼り付けて Enter。");
    changed |= DrawLiveToonPathInput("Def テクスチャ", material.LiveToonDefPath);
    ImGui::SetItemTooltip("R = 影しきい値の補正（0.5 で変化なし）、B = 視線角度ランプのマスク");
    changed |= EditorProps::Checkbox("Def の G をスムースネスに使う", &material.LiveToonDefSmoothness);
    ImGui::SetItemTooltip("有効時は白ほどハイライトが鋭くなります。無効時は G で影境界のぼかしを調整します。");
    changed |= EditorProps::SliderFloat("Def の強さ", &material.LiveToonDefStrength, 0.0f, 2.0f);
    changed |= DrawLiveToonPathInput("顔陰影反転", material.LiveToonFacePath);
    ImGui::SetItemTooltip("R = 影側でも光を残す領域（頬など）");
    changed |= EditorProps::SliderFloat("顔陰影反転の強さ", &material.LiveToonFaceStrength, 0.0f, 1.0f);
    changed |= DrawLiveToonRampInput("質感ランプ", material.LiveToonTextureRampPath, LiveToonRampKind::ViewAngle,
                                    m_AssetRoot);
    ImGui::SetItemTooltip("横軸 = 視線角度（左 = 正面、右 = 縁）。オーロラ素材・偏光塗料風の色変化");
    changed |= EditorProps::SliderFloat("質感ランプ（乗算）", &material.LiveToonTextureRampMultiply, 0.0f, 1.0f);
    changed |= EditorProps::SliderFloat("質感ランプ（加算）", &material.LiveToonTextureRampAdd, 0.0f, 1.0f);

    ImGui::SeparatorText("学マス方式（シェードカラー / キャラ別ランプ / 汗）");
    changed |= EditorProps::Checkbox("Def を学マス配置で読む", &material.LiveToonDefGakumasLayout);
    ImGui::SetItemTooltip("R = 陰影オフセット（& リムマスク）、G = スムースネス、B = メタリック、A = スペキュラマスク");
    ImGui::BeginDisabled(!material.LiveToonDefGakumasLayout && material.LiveToonLayerPath.empty());
    changed |= EditorProps::SliderFloat("リムマスクの効き", &material.LiveToonRimMaskStrength, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Def の R（0〜0.5 を 0〜1 に引き伸ばし）でリムを抑える量。凹んだ所にリムが乗らなくなります。");
    changed |= EditorProps::SliderFloat("スペキュラマスクの効き", &material.LiveToonSpecularMaskStrength, 0.0f, 1.0f);
    ImGui::EndDisabled();
    changed |= DrawLiveToonPathInput("シェードカラー", material.LiveToonShadeColorPath);
    ImGui::SetItemTooltip("RGB = 影色（落ち影も同じ色）、A = 肌領域のマスク（白 = 肌）");
    ImGui::BeginDisabled(material.LiveToonShadeColorPath.empty());
    changed |= EditorProps::SliderFloat("シェードカラーの強さ", &material.LiveToonShadeColorStrength, 0.0f, 1.0f);
    ImGui::EndDisabled();
    changed |= DrawLiveToonRampInput("キャラ陰影ランプ", material.LiveToonShadowRampPath, LiveToonRampKind::PackedShadow,
                                    m_AssetRoot);
    ImGui::SetItemTooltip("1024x4 の横長ランプ。RGB = 肌の乗算色、A = 肌以外のカラー↔シェードカラーの補間。\n"
                          "キャラ（肌の系統色）ごとに最大 6 枚。7 枚目以降はシーン共通のランプを使います。");
    changed |= EditorProps::SliderInt("質感ランプの行", &material.LiveToonTextureRampRow, 0, 7,
                                material.LiveToonTextureRampRow == 0 ? "自動" : "%d");
    ImGui::SetItemTooltip("ライト応答の質感ランプ（ライブスタイル設定）の何行目を使うか。0 = マテリアルクラスから自動。");
    changed |= DrawLiveToonPathInput("レイヤー（汗）", material.LiveToonLayerPath);
    ImGui::SetItemTooltip("2:1 の画像。左半分 = カラー（A = 下地とのブレンド）、右半分 = Def（学マス配置）。");
    ImGui::BeginDisabled(material.LiveToonLayerPath.empty());
    changed |= EditorProps::SliderFloat("汗の量", &material.LiveToonLayerBlend, 0.0f, 1.0f);
    ImGui::EndDisabled();

    ImGui::SeparatorText("球面法線補間 (SNI)");
    ImGui::TextWrapped("頭部を球面として法線を補間し、トゥーン陰影の境界を滑らかにする");
    bool sniChanged = false;
    sniChanged |= EditorProps::Checkbox("有効", reinterpret_cast<bool*>(&material.SniEnabled));
    ImGui::SetItemTooltip("SNI を有効にする。");
    sniChanged |= EditorProps::SliderFloat3("球中心 (ワールド)", &material.SniSphereCenter.x, -10.0f, 10.0f, "%.3f");
    ImGui::SetItemTooltip("球の中心位置（ワールド空間）");
    sniChanged |= EditorProps::SliderFloat3("球半径 (楕円対応)", &material.SniSphereRadius.x, 0.01f, 5.0f, "%.3f");
    ImGui::SetItemTooltip("球の半径（X/Y/Z 独立）");

    if (sniChanged)
    {
        BeginUndoCapture(entity, before);
    }

    if (changed)
    {
        BeginUndoCapture(entity, before);
    }

    if (!isManualMode && IsModelMaterialEntity(entity))
    {
        if (EditorWidgets::InspectorSection("シェーディングパラメータ", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool partChanged = false;
            for (int i = 0; i < IM_ARRAYSIZE(shaderClassValues); ++i)
            {
                const int classId = shaderClassValues[i];
                if (classId >= 0 && classId < kMaterialPartParamCount)
                {
                    partChanged |= DrawMaterialPartParams(shaderClasses[i], material.PartParams[classId]);
                }
            }
            if (partChanged)
            {
                BeginUndoCapture(entity, before);
            }
        }
    }

    if (isManualMode && IsModelMaterialEntity(entity))
    {
        if (EditorWidgets::InspectorSection("ディファード Toon / PBR", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool toonChanged = false;
            toonChanged |= EditorProps::SliderFloat("法線ブレンド", &material.NormalBlend, 0.0f, 1.0f);
            toonChanged |= EditorProps::SliderFloat("法線バイアス", &material.NormalBias, -1.0f, 1.0f);
            toonChanged |= EditorProps::SliderFloat("ベース彩度", &material.BaseSaturation, 0.0f, 3.0f);
            toonChanged |= EditorProps::SliderFloat("ベース明度", &material.BaseBrightness, 0.0f, 3.0f);
            toonChanged |= EditorProps::SliderFloat("かわいいブレンド", &material.KawaiiBlend, 0.0f, 1.0f);
            if (toonChanged)
            {
                BeginUndoCapture(entity, before);
            }
        }

        if (EditorWidgets::InspectorSection("影", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool shadowChanged = false;
            shadowChanged |= EditorProps::SliderFloat("影しきい値", &material.ShadowThreshold, 0.0f, 1.0f);
            shadowChanged |= EditorProps::SliderFloat("影ぼかし", &material.ShadowSoftness, 0.0f, 0.5f);
            shadowChanged |= EditorProps::SliderFloat("影の強さ", &material.ShadowStrength, 0.0f, 2.0f);
            shadowChanged |= EditorProps::SliderFloat("中間色の強さ", &material.MidStrength, 0.0f, 2.0f);
            shadowChanged |= EditorProps::SliderFloat("明部の強さ", &material.LitStrength, 0.0f, 2.0f);
            shadowChanged |= EditorProps::SliderFloat("影しきい値", &material.CastShadowThreshold, 0.0f, 1.0f);
            shadowChanged |= EditorProps::SliderFloat("影ぼかし", &material.CastShadowSoftness, 0.0f, 0.5f);
            if (shadowChanged)
            {
                BeginUndoCapture(entity, before);
            }
        }

        if (EditorWidgets::InspectorSection("ライティング", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool lightingChanged = false;
            lightingChanged |= EditorProps::SliderFloat("リム強度", &material.RimStrength, 0.0f, 2.0f);
            lightingChanged |= EditorProps::SliderFloat("リムしきい値", &material.RimThreshold, 0.0f, 1.0f);
            lightingChanged |= EditorProps::SliderFloat("リムぼかし", &material.RimSoftness, 0.001f, 0.50f, "%.3f");
            lightingChanged |= EditorProps::SliderFloat("リムカーブ", &material.RimPower, 0.05f, 6.0f, "%.2f");
            lightingChanged |= EditorProps::ColorEdit3("リム色", &material.RimColor.x, ImGuiColorEditFlags_Float);
            lightingChanged |= EditorProps::SliderFloat("ベース色混合", &material.RimAlbedoBlend, 0.0f, 1.0f);
            lightingChanged |= EditorProps::SliderFloat("ライト色混合", &material.RimLightBlend, 0.0f, 1.0f);
            lightingChanged |= EditorProps::SliderFloat("スペキュラ強度", &material.SpecularStrength, 0.0f, 2.0f);
            lightingChanged |= EditorProps::SliderFloat("スペキュラしきい値", &material.SpecularThreshold, 0.0f, 1.0f);
            if (lightingChanged)
            {
                BeginUndoCapture(entity, before);
            }
        }

        if (EditorWidgets::InspectorSection("肌", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool skinChanged = false;
            skinChanged |= EditorProps::SliderFloat("肌散乱強度", &material.SkinScatterStrength, 0.0f, 3.0f);
            skinChanged |= EditorProps::SliderFloat("肌散乱ラップ", &material.SkinScatterWrap, 0.0f, 1.0f);
            skinChanged |= EditorProps::SliderFloat("肌逆光強度", &material.SkinBacklightStrength, 0.0f, 3.0f);
            skinChanged |= EditorProps::SliderFloat("肌リム散乱強度", &material.SkinRimScatterStrength, 0.0f, 3.0f);
            skinChanged |= EditorProps::SliderFloat("スペキュラ強度", &material.SkinOilSpecularStrength, 0.0f, 3.0f);
            skinChanged |= EditorProps::SliderFloat("肌影散乱", &material.SkinShadowScatter, 0.0f, 1.0f);
            if (skinChanged)
            {
                BeginUndoCapture(entity, before);
            }
        }
    }

    bool useTexture = material.UseTexture != 0;
    if (EditorProps::Checkbox("テクスチャ使用", &useTexture))
    {
        BeginUndoCapture(entity, before);
        material.UseTexture = static_cast<int>(useTexture);
    }
    if (EditorProps::Checkbox("透明", &material.IsTransparent))
    {
        BeginUndoCapture(entity, before);
    }
    if (EditorProps::Checkbox("両面 (Mesh Shader)", &material.DoubleSided))
    {
        BeginUndoCapture(entity, before);
    }
    if (EditorProps::Checkbox("ポストプロセスを受ける", &material.ReceivingPostProcess))
    {
        BeginUndoCapture(entity, before);
    }
    ImGui::Text("テクスチャID: %d", material.TextureID);
    const char* statusText;
    if (material.TexturePath.empty())
    {
        statusText = "(なし)";
    }
    else
    {
        statusText = material.TexturePath.c_str();
    }
    ImGui::Text("テクスチャパス: %s", statusText);

    static EntityID editingEntity = g_kINVALID_ENTITY;
    static char texturePath[260]{};
    if (editingEntity != entity)
    {
        editingEntity = entity;
        strncpy_s(texturePath, material.TexturePath.c_str(), _TRUNCATE);
    }

    ImGui::InputText(EditorProps::RowLabel("テクスチャパス").c_str(), texturePath, IM_ARRAYSIZE(texturePath));
    if (ImGui::Button("テクスチャ適用"))
    {
        BeginUndoCapture(entity, before);
        MaterialSystem::SetTexture(entity, texturePath);
    }
    ImGui::SameLine();
    if (ImGui::Button("テクスチャ解除"))
    {
        texturePath[0] = '\0';
        BeginUndoCapture(entity, before);
        MaterialSystem::SetTexture(entity, "");
    }

    if (ImGui::BeginDragDropTarget())
    {
        if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
        {
            if (payload->DataSize == sizeof(AssetDragPayload))
            {
                const auto* asset = static_cast<const AssetDragPayload*>(payload->Data);
                if (asset->Type == AssetType::Texture)
                {
                    const auto path = MaterialManager::Registry().Resolve(asset->Handle).generic_string();
                    if (!path.empty())
                    {
                        BeginUndoCapture(entity, before);
                        MaterialSystem::SetTexture(entity, path.c_str());
                    }
                }
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
        {
            const char* path = static_cast<const char*>(payload->Data);
            if (path && IsTextureFile(path))
            {
                strncpy_s(texturePath, path, _TRUNCATE);
                BeginUndoCapture(entity, before);
                MaterialSystem::SetTexture(entity, path);
            }
        }
        ImGui::EndDragDropTarget();
    }

    UINT width = 0;
    UINT height = 0;
    if (TextureManager::GetTextureSize(material.TextureID, width, height))
    {
        ImGui::Text("サイズ: %u x %u", width, height);
        D3D12_GPU_DESCRIPTOR_HANDLE handle = FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(material.TextureID) * FrameConstants::GetCbvIncrementSize();
        ImGui::Image((ImTextureID)handle.ptr, ImVec2(96.0f, 96.0f));
    }
}

void ImGuiManager::DrawToonMeshOutlineInspector(EntityID entity, bool embeddedInInspector)
{
    if (!ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        return;
    }

    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);

    // Resolve components/resources once for this draw, rather than once per table row.
    const bool hasStaticModel = ComponentManager::HasComponent<StaticModelComponent>(entity);
    const auto* staticModel = hasStaticModel
                                  ? ModelManager::GetStaticModel(
                                        ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId)
                                  : nullptr;
    const auto* animationModel =
        ComponentManager::HasComponent<AnimationModelComponent>(entity)
            ? ModelManager::GetAnimModel(
                  ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).ModelId)
            : nullptr;
    const UINT meshCount = hasStaticModel ? (staticModel ? staticModel->GetMeshCount() : 0)
                                          : (animationModel ? animationModel->GetMeshCount() : 0);
    const auto* resourceMap =
        staticModel ? &staticModel->GetResourceMap() : (animationModel ? &animationModel->GetResourceMap() : nullptr);
    auto getStaticMesh = [&](UINT index) -> const StaticMeshData* {
        return staticModel && index < staticModel->GetMeshCount() ? &staticModel->GetMeshData(index) : nullptr;
    };
    auto getAnimMesh = [&](UINT index) -> const MeshData* {
        return animationModel && index < animationModel->GetMeshCount() ? &animationModel->GetMeshData(index) : nullptr;
    };

    if (meshCount == 0)
    {
        if (!embeddedInInspector)
        {
            ImGui::TextUnformatted("メッシュがありません");
        }
        return;
    }

    bool opened = true;
    if (embeddedInInspector)
    {
        opened = ImGui::TreeNode("メッシュアウトライン上書き");
    }
    if (!opened)
    {
        return;
    }

    EntitySnapshot before = CaptureEntity(entity);
    bool changed = false;
    auto ensureOverrideSize = [&]() {
        if (material.ToonMeshOutlineOverrides.size() < meshCount)
        {
            material.ToonMeshOutlineOverrides.resize(meshCount, MeshOutlineOverride::Auto);
        }
    };
    auto ensureWidthScaleSize = [&]() {
        if (material.ToonMeshOutlineWidthScales.size() < meshCount)
        {
            material.ToonMeshOutlineWidthScales.resize(meshCount, 1.0f);
        }
    };

    if (ImGui::Button("すべて自動"))
    {
        material.ToonMeshOutlineOverrides.assign(meshCount, MeshOutlineOverride::Auto);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("すべてオン"))
    {
        material.ToonMeshOutlineOverrides.assign(meshCount, MeshOutlineOverride::ForceOn);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("すべてオフ"))
    {
        material.ToonMeshOutlineOverrides.assign(meshCount, MeshOutlineOverride::ForceOff);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("幅リセット"))
    {
        material.ToonMeshOutlineWidthScales.assign(meshCount, 1.0f);
        changed = true;
    }

    const char* overrideItems[] = {"自動", "オン", "オフ"};
    constexpr ImGuiTableFlags tableFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;

    float tableHeight;
    if (embeddedInInspector)
    {
        tableHeight = 260.0f;
    }
    else
    {
        tableHeight = max(180.0f, ImGui::GetContentRegionAvail().y);
    }
    if (ImGui::BeginTable("MeshOutlineOverrideTable", 7, tableFlags, ImVec2(0.0f, tableHeight)))
    {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.0f);
        ImGui::TableSetupColumn("メッシュ");
        ImGui::TableSetupColumn("マテリアル");
        ImGui::TableSetupColumn("部位", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        ImGui::TableSetupColumn("自動", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("上書き", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("幅倍率", ImGuiTableColumnFlags_WidthFixed, 112.0f);
        ImGui::TableHeadersRow();

        ForEachVisibleModelMesh(resourceMap, meshCount, [&](uint32_t i) {
            const char* meshName = "(unnamed)";
            const char* materialName = "(none)";
            float materialPartId = 10.0f;
            bool defaultOutline = true;
            if (const auto* mesh = getStaticMesh(i))
            {
                meshName = mesh->MeshName.empty() ? "(unnamed)" : mesh->MeshName.c_str();
                materialName = mesh->MaterialName.empty() ? "(none)" : mesh->MaterialName.c_str();
                materialPartId = mesh->MaterialPartId;
                defaultOutline = mesh->DefaultToonOutlineEnabled;
            }
            else if (const auto* mesh = getAnimMesh(i))
            {
                meshName = mesh->MeshName.empty() ? "(unnamed)" : mesh->MeshName.c_str();
                materialName = mesh->MaterialName.empty() ? "(none)" : mesh->MaterialName.c_str();
                materialPartId = mesh->MaterialPartId;
                defaultOutline = mesh->DefaultToonOutlineEnabled;
            }

            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%u", i);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(meshName);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(materialName);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.0f", materialPartId);
            ImGui::TableSetColumnIndex(4);
            const char* statusTextValue;
            if (defaultOutline)
            {
                statusTextValue = "オン";
            }
            else
            {
                statusTextValue = "オフ";
            }
            ImGui::TextUnformatted(statusTextValue);
            ImGui::TableSetColumnIndex(5);

            MeshOutlineOverride overrideValue = MeshOutlineOverride::Auto;
            if (i < material.ToonMeshOutlineOverrides.size())
            {
                overrideValue = material.ToonMeshOutlineOverrides[i];
            }
            int overrideIndex = static_cast<int>(overrideValue);
            if (ImGui::SetNextItemWidth(-FLT_MIN),
                ImGui::Combo("##Override", &overrideIndex, overrideItems, IM_ARRAYSIZE(overrideItems)))
            {
                ensureOverrideSize();
                material.ToonMeshOutlineOverrides[i] = static_cast<MeshOutlineOverride>(overrideIndex);
                changed = true;
            }
            ImGui::TableSetColumnIndex(6);
            float widthScale = 1.0f;
            if (i < material.ToonMeshOutlineWidthScales.size())
            {
                widthScale = material.ToonMeshOutlineWidthScales[i];
            }
            if (ImGui::SetNextItemWidth(-FLT_MIN), EditorProps::SliderFloat("##WidthScale", &widthScale, 0.0f, 3.0f, "%.2f"))
            {
                ensureWidthScaleSize();
                material.ToonMeshOutlineWidthScales[i] = widthScale;
                changed = true;
            }
            ImGui::PopID();
        });
        ImGui::EndTable();
    }

    if (changed)
    {
        BeginUndoCapture(entity, before);
    }
    if (embeddedInInspector)
    {
        ImGui::TreePop();
    }
}

void ImGuiManager::ApplyMeshShadingOverridesToModel(EntityID entity)
{
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        return;
    }

    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    // すべて「自動」の上書きは上書きなしと同じなので空にする（シーンにも残さない）
    if (std::all_of(material.MeshShadingOverrides.begin(), material.MeshShadingOverrides.end(),
                    [](MeshShadingOverride value) { return value == MeshShadingOverride::Auto; }))
    {
        material.MeshShadingOverrides.clear();
    }
    vector<int> overridePartIds;
    overridePartIds.reserve(material.MeshShadingOverrides.size());
    for (MeshShadingOverride value : material.MeshShadingOverrides)
    {
        overridePartIds.push_back(static_cast<int>(value));
    }
    // ここでは ShaderClassMode を変更しない。
    // シーン読み込み時（EditorScene）にも呼ばれるため、ここで自動へ戻すと
    // 保存した「手動 → トゥーン」などが読み込みのたびに上書きされてしまう。
    // 自動への切り替えは、メッシュシェーディング上書きを UI で編集したときだけ行う（DrawMeshShadingInspector）。

    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto& comp = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
        if (auto* model = ModelManager::GetStaticModel(comp.ModelId))
        {
            model->ApplyMeshShadingOverridePartIds(GraphicsDevice::GetDevice(), overridePartIds);
        }
    }
    else if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        const auto& comp = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
        if (auto* model = ModelManager::GetAnimModel(comp.ModelId))
        {
            model->ApplyMeshShadingOverridePartIds(overridePartIds);
        }
    }
}

void ImGuiManager::DrawMeshShadingInspector(EntityID entity, bool embeddedInInspector)
{
    if (!ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        return;
    }

    auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);

    // Resolve components/resources once for this draw, rather than once per table row.
    const bool hasStaticModel = ComponentManager::HasComponent<StaticModelComponent>(entity);
    const auto* staticModel = hasStaticModel
                                  ? ModelManager::GetStaticModel(
                                        ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId)
                                  : nullptr;
    const auto* animationModel =
        ComponentManager::HasComponent<AnimationModelComponent>(entity)
            ? ModelManager::GetAnimModel(
                  ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).ModelId)
            : nullptr;
    const UINT meshCount = hasStaticModel ? (staticModel ? staticModel->GetMeshCount() : 0)
                                          : (animationModel ? animationModel->GetMeshCount() : 0);
    const auto* resourceMap =
        staticModel ? &staticModel->GetResourceMap() : (animationModel ? &animationModel->GetResourceMap() : nullptr);
    auto getStaticMesh = [&](UINT index) -> const StaticMeshData* {
        return staticModel && index < staticModel->GetMeshCount() ? &staticModel->GetMeshData(index) : nullptr;
    };
    auto getAnimMesh = [&](UINT index) -> const MeshData* {
        return animationModel && index < animationModel->GetMeshCount() ? &animationModel->GetMeshData(index) : nullptr;
    };

    if (meshCount == 0)
    {
        if (!embeddedInInspector)
        {
            ImGui::TextUnformatted("メッシュがありません");
        }
        return;
    }

    bool opened = true;
    if (embeddedInInspector)
    {
        opened = ImGui::TreeNode("メッシュシェーディング上書き");
    }
    if (!opened)
    {
        return;
    }

    EntitySnapshot before = CaptureEntity(entity);
    bool changed = false;
    auto ensureOverrideSize = [&]() {
        if (material.MeshShadingOverrides.size() < meshCount)
        {
            material.MeshShadingOverrides.resize(meshCount, MeshShadingOverride::Auto);
        }
    };

    if (ImGui::Button("すべて自動"))
    {
        material.MeshShadingOverrides.assign(meshCount, MeshShadingOverride::Auto);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("すべて髪##MeshShading"))
    {
        material.MeshShadingOverrides.assign(meshCount, MeshShadingOverride::Hair);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("すべて肌##MeshShading"))
    {
        material.MeshShadingOverrides.assign(meshCount, MeshShadingOverride::Skin);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("すべてPBR##MeshShading"))
    {
        material.MeshShadingOverrides.assign(meshCount, MeshShadingOverride::PBR);
        changed = true;
    }

    const char* shadingItems[] = {"自動",         "透明",       "髪",
                                  "服",           "肌",         "トゥーン",
                                  "影",           "メタリック", "セルフシャドウ",
                                  "ライティング", "目",         "非ライティング",
                                  "PBR",          "BRDF",       "BTDF",
                                  "BSDF", "トゥーン白目", "トゥーン虹彩", "トゥーン瞳ハイライト"};
    const int shadingValues[] = {
        static_cast<int>(MeshShadingOverride::Auto),       static_cast<int>(MeshShadingOverride::Transparent),
        static_cast<int>(MeshShadingOverride::Hair),       static_cast<int>(MeshShadingOverride::Cloth),
        static_cast<int>(MeshShadingOverride::Skin),       static_cast<int>(MeshShadingOverride::Toon),
        static_cast<int>(MeshShadingOverride::Shadow),     static_cast<int>(MeshShadingOverride::Metallic),
        static_cast<int>(MeshShadingOverride::SelfShadow), static_cast<int>(MeshShadingOverride::Lit),
        static_cast<int>(MeshShadingOverride::Eye),        static_cast<int>(MeshShadingOverride::Unlit),
        static_cast<int>(MeshShadingOverride::PBR),        static_cast<int>(MeshShadingOverride::BRDF),
        static_cast<int>(MeshShadingOverride::BTDF),       static_cast<int>(MeshShadingOverride::BSDF),
        static_cast<int>(MeshShadingOverride::ToonSclera), static_cast<int>(MeshShadingOverride::ToonIris),
        static_cast<int>(MeshShadingOverride::ToonEyeHighlight),
    };

    auto getAutoLabel = [](float materialPartId) -> const char* {
        const int part = static_cast<int>(materialPartId + 0.5f);
        switch (part)
        {
            case static_cast<int>(MeshShadingOverride::ToonSclera):
                return "白目";
            case static_cast<int>(MeshShadingOverride::ToonIris):
                return "虹彩";
            case static_cast<int>(MeshShadingOverride::ToonEyeHighlight):
                return "瞳ハイライト";
            case static_cast<int>(ShaderClass::Hair):
                return "髪";
            case static_cast<int>(ShaderClass::Cloth):
                return "服";
            case static_cast<int>(ShaderClass::Skin):
                return "肌";
            case static_cast<int>(ShaderClass::Toon):
                return "トゥーン";
            case static_cast<int>(ShaderClass::PBR):
                return "PBR";
            case static_cast<int>(ShaderClass::BRDF):
                return "BRDF";
            case static_cast<int>(ShaderClass::BTDF):
                return "BTDF";
            case static_cast<int>(ShaderClass::BSDF):
                return "BSDF";
            default:
                return "自動";
        }
    };

    constexpr ImGuiTableFlags tableFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;

    float tableHeight;
    if (embeddedInInspector)
    {
        tableHeight = 260.0f;
    }
    else
    {
        tableHeight = max(180.0f, ImGui::GetContentRegionAvail().y);
    }
    if (ImGui::BeginTable("MeshShadingOverrideTable", 5, tableFlags, ImVec2(0.0f, tableHeight)))
    {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.0f);
        ImGui::TableSetupColumn("メッシュ");
        ImGui::TableSetupColumn("マテリアル");
        ImGui::TableSetupColumn("部位", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        ImGui::TableSetupColumn("シェーディング", ImGuiTableColumnFlags_WidthFixed, 128.0f);
        ImGui::TableHeadersRow();

        ForEachVisibleModelMesh(resourceMap, meshCount, [&](uint32_t i) {
            const char* meshName = "(unnamed)";
            const char* materialName = "(none)";
            float materialPartId = 10.0f;
            if (const auto* mesh = getStaticMesh(i))
            {
                meshName = mesh->MeshName.empty() ? "(unnamed)" : mesh->MeshName.c_str();
                materialName = mesh->MaterialName.empty() ? "(none)" : mesh->MaterialName.c_str();
                materialPartId = mesh->MaterialPartId;
            }
            else if (const auto* mesh = getAnimMesh(i))
            {
                meshName = mesh->MeshName.empty() ? "(unnamed)" : mesh->MeshName.c_str();
                materialName = mesh->MaterialName.empty() ? "(none)" : mesh->MaterialName.c_str();
                materialPartId = mesh->MaterialPartId;
            }

            MeshShadingOverride overrideValue = MeshShadingOverride::Auto;
            if (i < material.MeshShadingOverrides.size())
            {
                overrideValue = material.MeshShadingOverrides[i];
            }
            int comboIndex = 0;
            for (int valueIndex = 0; valueIndex < IM_ARRAYSIZE(shadingValues); ++valueIndex)
            {
                if (static_cast<int>(overrideValue) == shadingValues[valueIndex])
                {
                    comboIndex = valueIndex;
                    break;
                }
            }

            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%u", i);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(meshName);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(materialName);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.0f", materialPartId);
            ImGui::TableSetColumnIndex(4);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::Combo("##ShadingOverride", &comboIndex, shadingItems, IM_ARRAYSIZE(shadingItems)))
            {
                ensureOverrideSize();
                material.MeshShadingOverrides[i] = static_cast<MeshShadingOverride>(shadingValues[comboIndex]);
                changed = true;
            }
            ImGui::PopID();
        });
        ImGui::EndTable();
    }

    if (changed)
    {
        // 上書きを UI で編集したときだけ自動へ（上書きはメッシュ単位のパーツ ID で、自動モードで効く）
        material.ShaderClassMode = MaterialMode::Auto;
        ApplyMeshShadingOverridesToModel(entity);
        BeginUndoCapture(entity, before);
    }
    if (embeddedInInspector)
    {
        ImGui::TreePop();
    }
}

void ImGuiManager::DrawLightInspector(EntityID entity)
{
    if (!ComponentManager::HasComponent<LightComponent>(entity))
    {
        return;
    }

    if (!EditorWidgets::InspectorSection("ライト", ImGuiTreeNodeFlags_DefaultOpen))
    {
        return;
    }

    auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
    EntitySnapshot before = CaptureEntity(entity);
    bool changed = false;
    const char* lightTypes[] = {"Directional", "Point", "Spot", "Volume", "Rect (エリア)", "Capsule"};
    int typeIndex = static_cast<int>(light.Type);
    if (ImGui::Combo(EditorProps::RowLabel("ライトタイプ").c_str(), &typeIndex, lightTypes, IM_ARRAYSIZE(lightTypes)))
    {
        changed = true;
        light.Type = static_cast<LightType>(typeIndex);
        RefreshLightEntityName(entity, light.Type);
        ApplyLightEntityToRuntime(entity);
    }

    changed |= EditorProps::Checkbox("有効", &light.IsActive);
    changed |= EditorProps::Checkbox("デバッグ描画", &light.DrawDebug);
    changed |= EditorProps::Checkbox("物理ベース", &light.PhysicallyBased);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip(
            "オン: 従来の減衰。オフ: 範囲内は一定の強度、末端1mのみ減衰。\n照明経路・影とは独立して切り替えます。");
    }
    if (light.Type == LightType::Capsule)
    {
        changed |= EditorProps::DragFloat("カプセル長", &light.CapsuleLength, 0.05f, 0.0f, 100.0f);
        changed |= EditorProps::DragFloat("カプセル半径", &light.CapsuleRadius, 0.01f, 0.0f, 10.0f);
        light.CastShadow = false;
        ImGui::TextDisabled("方向を軸とする線光源。影・MegaLightsサンプリングは非対応。");
    }
    const char* renderModes[] = {"Physical", "Decal (軽量)", "Emission Only", "局所反射プローブ"};
    int renderMode = static_cast<int>(light.RenderMode);
    if (ImGui::Combo(EditorProps::RowLabel("照明経路").c_str(), &renderMode, renderModes, IM_ARRAYSIZE(renderModes)))
    {
        light.RenderMode = static_cast<LightRenderMode>(renderMode);
        if (light.RenderMode == LightRenderMode::Decal || light.RenderMode == LightRenderMode::EmissionOnly)
        {
            light.CastShadow = false;
            light.AffectsVolumetrics = false;
            light.VolumeDensity = 0.0f;
            light.AffectsForward = false;
        }
        if (light.RenderMode == LightRenderMode::EmissionOnly)
        {
            light.AffectsOpaque = false;
        }
        changed = true;
    }
    if (!ComponentManager::HasComponent<SunComponent>(entity))
    {
        const auto* shot = ComponentManager::HasComponent<NameComponent>(light.ShotCamera)
                               ? &ComponentManager::GetComponentUnchecked<NameComponent>(light.ShotCamera)
                               : nullptr;
        if (ImGui::BeginCombo(EditorProps::RowLabel("ショットカメラ").c_str(), shot ? shot->Name.c_str() : "すべてのカメラ"))
        {
            if (ImGui::Selectable("すべてのカメラ", light.ShotCamera == g_kINVALID_ENTITY))
            {
                light.ShotCamera = g_kINVALID_ENTITY;
                changed = true;
            }
            for (const EntityID camera : World::GetView<CameraComponent, NameComponent>())
            {
                ImGui::PushID(static_cast<int>(camera));
                const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(camera).Name;
                if (ImGui::Selectable(name.c_str(), camera == light.ShotCamera))
                {
                    light.ShotCamera = camera;
                    changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (light.RenderMode == LightRenderMode::ReflectionProbe)
    {
        char path[1024]{};
        strncpy_s(path, light.ReflectionTexturePath.c_str(), _TRUNCATE);
        if (ImGui::InputText(EditorProps::RowLabel("HDR 環境マップ").c_str(), path, sizeof(path), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            light.ReflectionTexturePath = path;
            changed = true;
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(AssetPayloadType);
                payload && payload->DataSize == sizeof(AssetDragPayload))
            {
                AssetDragPayload asset{};
                memcpy(&asset, payload->Data, sizeof(asset));
                const auto resolved = MaterialManager::Registry().Resolve(asset.Handle);
                if (asset.Type == AssetType::Texture && !resolved.empty())
                {
                    light.ReflectionTexturePath = MakeRelativeAssetPath(resolved);
                    changed = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        changed |= EditorProps::DragFloat("反射範囲", &light.Range, 0.1f, 0.1f, 10000.0f, "%.2f m");
        changed |= EditorProps::DragFloat("境界のぼかし幅", &light.ReflectionBlendDistance, 0.05f, 0.01f,
                                    max(light.Range, 0.01f), "%.2f m");
        changed |= EditorProps::DragFloat("反射強度", &light.Intensity, 0.02f, 0.0f, 16.0f);
        changed |= EditorProps::SliderFloat("DXR と混ぜ始める粗さ", &light.ReflectionDxrRoughness, 0.0f, 1.0f);
        if (changed)
        {
            BeginUndoCapture(entity, before);
            ApplyLightEntityToRuntime(entity);
        }
        return;
    }
    changed |= EditorProps::Checkbox("不透明に影響", &light.AffectsOpaque);
    changed |= EditorProps::Checkbox("Forwardに影響", &light.AffectsForward);
    ImGui::BeginDisabled(light.Type == LightType::Capsule);
    changed |= EditorProps::Checkbox("大気・ボリュームに影響", &light.AffectsVolumetrics);
    ImGui::EndDisabled();
    changed |= EditorProps::DragFloat("ライト優先度", &light.Priority, 0.05f, -10.0f, 10.0f);
    {
        // 学マス方式：キャラ用（トゥーン）と背景用のライトを分ける
        bool environment = (light.LightingChannels & 1) != 0;
        bool character = (light.LightingChannels & 2) != 0;
        // 2 つとも「ラベル左・チェック右」の行にそろえる（横並びにするとラベルの位置が左右で食い違う）
        bool channelChanged = EditorProps::Checkbox("背景を照らす", &environment);
        channelChanged |= EditorProps::Checkbox("キャラを照らす", &character);
        ImGui::SetItemTooltip("キャラ = ライブトゥーン系のマテリアル。片方だけにしたライトは MegaLights のグリッドに入りません。");
        if (channelChanged && (environment || character))
        {
            light.LightingChannels = (environment ? 1 : 0) | (character ? 2 : 0);
            changed = true;
        }
        changed |= EditorProps::SliderFloat("スペキュラ強度", &light.SpecularScale, 0.0f, 1.0f);
        ImGui::SetItemTooltip("ハイライトだけを弱めます（ディフューズは変わりません）。");
    }
    ImGui::BeginDisabled(light.RenderMode != LightRenderMode::Physical || light.Type == LightType::Capsule);
    changed |= EditorProps::Checkbox("影を描画", &light.CastShadow);
    ImGui::EndDisabled();
    if (light.Type == LightType::Directional)
    {
        ImGui::BeginDisabled(!light.CastShadow);
        changed |= EditorProps::Checkbox("影の向きを別にする", &light.UseShadowDirection);
        ImGui::SetItemTooltip("シャドウマップだけを別の向きから描きます（陰影の向きはそのまま）。\n"
                              "キャラ専用のライトと組み合わせると、顔に落ちる望ましくない影を避けられます。\n"
                              "レイトレーシングの影には適用されません。");
        if (light.UseShadowDirection)
        {
            changed |= EditorProps::DragFloat3("影の向き", &light.ShadowDirection.x, 0.01f, -1.0f, 1.0f, "%.2f");
            if (ImGui::SmallButton("ライトの向きをコピー"))
            {
                light.ShadowDirection = light.Direction;
                changed = true;
            }
        }
        ImGui::EndDisabled();
    }
    if (light.Type == LightType::Point || light.Type == LightType::Spot)
    {
        ImGui::BeginDisabled(!light.CastShadow || light.RenderMode != LightRenderMode::Physical);
        changed |= EditorProps::DragFloat("影のぼかし###ソース半径", &light.SourceRadius, 0.005f, 0.0f, 5.0f, "%.3f m",
                                    ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("発光面の半径です。値を大きくすると落ち影の輪郭が柔らかくなります。");
        }
        ImGui::EndDisabled();
    }
    if (light.Type == LightType::Point || light.Type == LightType::Spot || light.Type == LightType::Rect)
    {
        ImGui::BeginDisabled(light.RenderMode != LightRenderMode::Physical);
        changed |= EditorProps::Checkbox("MegaLights を許可", &light.AllowMegaLights);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("環境設定で MegaLights が有効なとき、不透明面をクラスターライトグリッドで評価します。\n"
                              "シャドウマップを割り当てられたライトは従来の経路のままです。");
        }
    }
    if (light.Type == LightType::Point || light.Type == LightType::Spot || light.Type == LightType::Rect)
    {
        char iesPath[1024]{};
        strncpy_s(iesPath, light.IesProfilePath.c_str(), _TRUNCATE);
        if (ImGui::InputText(EditorProps::RowLabel("IESプロファイル").c_str(), iesPath, sizeof(iesPath), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            light.IesProfilePath = iesPath;
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("参照##IES"))
        {
            filesystem::path path;
            if (ProceduralIO::OpenFileDialog(L"IESプロファイル (*.ies)\0*.ies\0", path))
            {
                light.IesProfilePath = MakeRelativeAssetPath(path);
                changed = true;
            }
        }
        if (!light.IesProfilePath.empty())
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("解除##IES"))
            {
                light.IesProfilePath.clear();
                changed = true;
            }
            changed |= EditorProps::SliderFloat("IES回転", &light.IesRotationDegrees, -180.0f, 180.0f, "%.1f deg");
        }
        ImGui::TextDisabled("Type C / TILT=NONE。ライト方向を配光の正面として使用。");
    }
    changed |= EditorProps::ColorEdit3("色", &light.Color.x);
    changed |= EditorProps::DragFloat("ライト強度", &light.Intensity, 0.01f, 0.0f, 20.0f);
    changed |= EditorProps::DragFloat("範囲", &light.Range, 0.05f, 0.1f, 100.0f);
    changed |= EditorProps::DragFloat3("ライト方向", &light.Direction.x, 0.01f, -1.0f, 1.0f);

    if (light.Type == LightType::Spot)
    {
        changed |= EditorProps::DragFloat("内角", &light.InnerAngle, 0.2f, 0.1f, 89.0f);
        changed |= EditorProps::DragFloat("外角", &light.OuterAngle, 0.2f, light.InnerAngle + 0.1f, 89.5f);
    }

    if (light.Type == LightType::Rect)
    {
        // 発光面は「ライト方向」を法線とする片面の矩形（LTC で評価）。
        changed |= EditorProps::DragFloat("幅", &light.AreaWidth, 0.01f, 0.01f, 50.0f, "%.2f m");
        changed |= EditorProps::DragFloat("高さ", &light.AreaHeight, 0.01f, 0.01f, 50.0f, "%.2f m");
        // MegaLights M7：発光面のテクスチャ（アセットブラウザからテクスチャをドロップ）
        char areaTexture[260]{};
        strncpy_s(areaTexture, light.AreaTexturePath.c_str(), _TRUNCATE);
        if (ImGui::InputText(EditorProps::RowLabel("発光テクスチャ").c_str(), areaTexture, sizeof(areaTexture), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            light.AreaTexturePath = areaTexture;
            changed = true;
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
            {
                AssetDragPayload asset{};
                if (payload->DataSize == sizeof(asset))
                {
                    memcpy(&asset, payload->Data, sizeof(asset));
                    const filesystem::path resolved = MaterialManager::Registry().Resolve(asset.Handle);
                    if (asset.Type == AssetType::Texture && !resolved.empty())
                    {
                        light.AreaTexturePath = MakeRelativeAssetPath(resolved);
                        changed = true;
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("MegaLights のグリッドで評価するとき、矩形ライトの発光面にテクスチャを貼ります（M7）。");
        }
        if (!light.AreaTexturePath.empty())
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("X##AreaTexture"))
            {
                light.AreaTexturePath.clear();
                changed = true;
            }
        }
    }
    if (light.Type == LightType::Volume)
    {
        const char* volumeShapes[] = {"円錐", "円柱"};
        int volumeShape = light.VolumeShape;
        if (ImGui::Combo(EditorProps::RowLabel("ボリューム形状").c_str(), &volumeShape, volumeShapes, IM_ARRAYSIZE(volumeShapes)))
        {
            light.VolumeShape = volumeShape;
            changed = true;
        }
        changed |= EditorProps::DragFloat("内角", &light.InnerAngle, 0.2f, 0.1f, 89.0f);
        changed |= EditorProps::DragFloat("外角", &light.OuterAngle, 0.2f, light.InnerAngle + 0.1f, 89.5f);
        changed |= EditorProps::DragFloat("ボリューム密度", &light.VolumeDensity, 0.01f, 0.0f, 30.0f);
    }
    else if (light.AffectsVolumetrics)
    {
        changed |= EditorProps::DragFloat("ボリューム密度", &light.VolumeDensity, 0.01f, 0.0f, 3.0f);
    }

    if (changed)
    {
        BeginUndoCapture(entity, before);
        ApplyLightEntityToRuntime(entity);
    }

    if (ComponentManager::HasComponent<SunComponent>(entity) &&
        DrawRemovableComponentHeader(entity, ComponentType::SUN, "Sun"))
    {
        auto& sun = ComponentManager::GetComponentUnchecked<SunComponent>(entity);
        bool sunChanged = false;
        sunChanged |= DrawAxisFloat3("注視点", sun.Target, 0.05f);
        ImGui::TextWrapped(
            "仮想の太陽です。位置からターゲットへ向かう平行光を放ちます。空の太陽は大気設定で描画します。");
        sunChanged |= EditorProps::Checkbox("Directional同期", &sun.SyncDirectionalLight);
        if (sunChanged)
        {
            Sun::Sync(entity);
        }
    }
}

bool ImGuiManager::DrawRemovableComponentHeader(EntityID entity, ComponentType type, const char* label)
{
    ImGui::PushID(label);
    // AllowOverlap：見出しの右端に重ねた削除ボタンを押せるようにする（押しても見出しは開閉しない）
    bool expanded =
        EditorWidgets::InspectorSection(label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    // 検索 / カテゴリで見出しが描かれなかったときは、ボタンもメニューも出さない
    const bool headerDrawn = ImGui::GetItemID() == ImGui::GetID(label);
    bool removeRequested = false;
    if (headerDrawn)
    {
        if (ImGui::BeginPopupContextItem("##InspectorComponentMenu"))
        {
            removeRequested |= ImGui::MenuItem("Remove Component");
            ImGui::EndPopup();
        }
        const ImVec2 headerMin = ImGui::GetItemRectMin();
        const ImVec2 headerMax = ImGui::GetItemRectMax();
        const float buttonSize = headerMax.y - headerMin.y;
        const ImVec2 cursorAfterHeader = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(headerMax.x - buttonSize, headerMin.y));
        removeRequested |= ImGui::Button("X##RemoveComponent", ImVec2(buttonSize, buttonSize));
        ImGui::SetItemTooltip("コンポーネントを削除");
        ImGui::SetCursorScreenPos(cursorAfterHeader);
    }
    if (removeRequested)
    {
        PushUndoSnapshot(CaptureEntity(entity));
        ComponentManager::RemoveComponent(entity, type);
        expanded = false;
    }
    ImGui::PopID();
    return expanded;
}

// 幅が足りないときは 4 → 2 → 1 列。テーブルを使わず、既存のボタン ID と操作順を保つ。
static int DrawInspectorButtonRow(const char* const* labels, int count)
{
    IM_ASSERT(count > 0);
    const float available = ImGui::GetContentRegionAvail().x;
    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x;
    float required = 0.0f;
    for (int i = 0; i < count; ++i)
    {
        const float textWidth = ImGui::CalcTextSize(labels[i], nullptr, true).x;
        required = std::max(required, textWidth + style.FramePadding.x * 2.0f);
    }
    int columns = count;
    while (columns > 1 && required * columns + gap * (columns - 1) > available)
    {
        columns /= 2;
    }
    const float width = std::floor((available - gap * (columns - 1)) / columns);
    int pressed = -1;
    for (int i = 0; i < count; ++i)
    {
        if (i % columns != 0)
        {
            ImGui::SameLine();
        }
        const bool last = i % columns == columns - 1;
        if (ImGui::Button(labels[i], ImVec2(last ? -FLT_MIN : width, 0.0f)))
        {
            pressed = i;
        }
        if (required > available && ImGui::IsItemHovered())
        {
            const std::string_view label(labels[i]);
            const auto visible = label.substr(0, label.find("##"));
            ImGui::SetTooltip("%.*s", static_cast<int>(visible.size()), visible.data());
        }
    }
    return pressed;
}

void ImGuiManager::DrawComponentInspector(EntityID entity)
{
    DrawNaturalScienceInspector(entity);
    if (EditorWidgets::InspectorSection("詳細"))
    {
        ImGui::Text("エンティティID: %u", entity);
        const char* statusText3;
        if (ComponentManager::HasComponent<NameComponent>(entity))
        {
            statusText3 = ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name.c_str();
        }
        else
        {
            statusText3 = "(none)";
        }
        ImGui::Text("名前: %s", statusText3);
        const char* statusText4;
        if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            statusText4 = "あり";
        }
        else
        {
            statusText4 = "なし";
        }
        ImGui::Text("メッシュ: %s", statusText4);
        const bool hasStaticModel = ComponentManager::HasComponent<StaticModelComponent>(entity);
        const bool hasAnimationModel = ComponentManager::HasComponent<AnimationModelComponent>(entity);
        if (hasStaticModel != hasAnimationModel)
        {
            int modelType = hasAnimationModel ? 1 : 0;
            const char* modelTypes[] = {"スタティックモデル", "アニメーションモデル"};
            ImGui::TextUnformatted("モデル種別");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::Combo("##ModelType", &modelType, modelTypes, IM_ARRAYSIZE(modelTypes)))
            {
                const auto before = CaptureEntity(entity);
                const string& path = hasAnimationModel ? before.AnimationModel.ModelPath : before.StaticModel.ModelPath;
                const bool convert = hasAnimationModel ? before.AnimationModel.IsConvert : before.StaticModel.IsConvert;
                XMFLOAT3 center{}, extents{};
                bool switched = false;
                if (!path.empty() && modelType == 1)
                {
                    const int id = ModelManager::LoadAnimModel(path.c_str(), convert);
                    if (auto* model = ModelManager::GetAnimModel(id))
                    {
                        center = model->GetAabbCenter();
                        extents = model->GetAabbExtents();
                        AnimationModelComponent animation;
                        animation.ModelId = id;
                        animation.ModelPath = path;
                        animation.IsConvert = convert;
                        ComponentManager::AddComponent(entity, ComponentTypeTraits<AnimationModelComponent>::value());
                        ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity) = move(animation);
                        ComponentManager::RemoveComponent(entity, ComponentTypeTraits<StaticModelComponent>::value());
                        switched = true;
                    }
                }
                else if (!path.empty())
                {
                    const int id = ModelManager::LoadStaticModel(path.c_str(), convert);
                    if (auto* model = ModelManager::GetStaticModel(id))
                    {
                        center = model->GetAabbCenter();
                        extents = model->GetAabbExtents();
                        ComponentManager::AddComponent(entity, ComponentTypeTraits<StaticModelComponent>::value());
                        ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity) = {id, path, convert};
                        ComponentManager::RemoveComponent(entity, ComponentTypeTraits<AnimationModelComponent>::value());
                        switched = true;
                    }
                }

                if (switched)
                {
                    if (ComponentManager::HasComponent<AABBComponent>(entity))
                    {
                        auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                        bounds.Center = center;
                        bounds.Extents = extents;
                    }
                    GpuSceneChanges::Notify(entity);
                    PushUndoSnapshot(before);
                }
                else
                {
                    AddLog("モデル種別を切り替えられませんでした: %s (%s)", path.c_str(), modelTypes[modelType]);
                }
            }
        }
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            ImGui::Text("静的モデル: あり");
        }
        else
        {
            ImGui::Text("静的モデル: なし");
        }
        if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            ImGui::Text("アニメーションモデル: あり");
            if (ImGui::Button("アニメーションをプレビュー・設定"))
            {
                AnimationPreviewWindow::OpenForSelection();
            }
        }
        else
        {
            ImGui::Text("アニメーションモデル: なし");
        }
        const char* statusText5;
        if (ComponentManager::HasComponent<SpriteComponent>(entity))
        {
            statusText5 = "あり";
        }
        else
        {
            statusText5 = "なし";
        }
        ImGui::Text("スプライト: %s", statusText5);
    }

    if (ComponentManager::HasComponent<CameraComponent>(entity) &&
        EditorWidgets::InspectorSection("カメラ", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const EntitySnapshot before = CaptureEntity(entity);
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
        bool changed = false;
        const bool isEditorCamera = entity == Camera::GetEditorCameraEntity();
        const bool isActive = entity == Camera::GetCameraEntity();
        ImGui::TextColored(isActive ? EditorPreferences::Success() : EditorPreferences::TextDim(), "%s",
                           isActive ? "現在の描画カメラ" : "非アクティブ");
        ImGui::TextUnformatted(isEditorCamera ? "種類: EditorCamera" : "種類: GameCamera");

        if (!isEditorCamera)
        {
            if (!camera.IsMainGameCamera)
            {
                if (ImGui::Button("メインGameCameraに設定"))
                {
                    Camera::SetMainGameCamera(entity);
                    changed = true;
                }
            }
            else
            {
                ImGui::TextColored(EditorPreferences::Success(), "Main GameCamera");
            }
            changed |= ImGui::InputInt(EditorProps::RowLabel("優先度").c_str(), &camera.Priority);

            ImGui::SeparatorText("VMDカメラアニメーション");
            ImGui::BeginDisabled(ProjectManager::IsPlaying());
            char vmdPath[1024]{};
            strncpy_s(vmdPath, camera.Animation.Path.c_str(), _TRUNCATE);
            if (ImGui::InputText(EditorProps::RowLabel("カメラVMD").c_str(), vmdPath, sizeof(vmdPath), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                camera.Animation.Path = vmdPath;
                camera.Animation.Error.clear();
                changed = true;
            }
            if (!camera.Animation.Path.empty() && !ImGui::IsItemActive())
            {
                ImGui::SetItemTooltip("%s", camera.Animation.Path.c_str());
            }
            const char* vmdActions[] = {"参照##CameraVmd", "解除##CameraVmd"};
            const int vmdAction = DrawInspectorButtonRow(vmdActions, camera.Animation.Path.empty() ? 1 : 2);
            if (vmdAction == 0)
            {
                filesystem::path path;
                if (ProceduralIO::OpenFileDialog(L"カメラモーション (*.vmd)\0*.vmd\0", path))
                {
                    camera.Animation.Path = MakeRelativeAssetPath(path);
                    camera.Animation.Error.clear();
                    changed = true;
                }
            }
            if (vmdAction == 1)
            {
                camera.Animation.Path.clear();
                camera.Animation.Error.clear();
                changed = true;
            }
            changed |= EditorProps::Checkbox("再生開始時にVMDを再生", &camera.Animation.PlayOnStart);
            changed |= EditorProps::Checkbox("カメラVMDをループ", &camera.Animation.Loop);
            changed |= EditorProps::DragFloat("カメラ再生速度", &camera.Animation.Speed, 0.01f, 0.0f, 10.0f);
            changed |= EditorProps::DragFloat("VMD座標の倍率", &camera.Animation.Scale, 0.01f, 0.001f, 1000.0f);
            changed |= EditorProps::DragFloat3("VMD位置補正", &camera.Animation.Offset.x, 0.01f);
            camera.Animation.Speed = max(0.0f, camera.Animation.Speed);
            camera.Animation.Scale = max(0.001f, camera.Animation.Scale);
            ImGui::EndDisabled();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("再生開始時のメインGameCameraに適用します。");
            ImGui::PopTextWrapPos();
            if (!camera.Animation.Error.empty())
            {
                ImGui::TextWrapped("%s", camera.Animation.Error.c_str());
            }
        }

        changed |= EditorProps::Checkbox("ユーザー操作を許可", &camera.AllowUserControl);
        changed |= EditorProps::DragFloat3("注視点", &camera.Target.x, 0.01f);
        changed |= EditorProps::Checkbox("平行投影", &camera.IsOrthographic);
        if (camera.IsOrthographic)
        {
            changed |= EditorProps::DragFloat("表示範囲の高さ", &camera.OrthographicHeight, 0.01f, 0.001f, 100000.0f);
            camera.OrthographicHeight = max(0.001f, camera.OrthographicHeight);
        }
        float fovDegrees = XMConvertToDegrees(camera.Fov);
        if (EditorProps::SliderFloat("視野角 (度)", &fovDegrees, 1.0f, 179.0f))
        {
            camera.Fov = XMConvertToRadians(fovDegrees);
            changed = true;
        }
        changed |= EditorProps::DragFloat("Near Clip", &camera.NearClip, 0.01f, 0.001f, 1000.0f);
        changed |= EditorProps::DragFloat(camera.IsOrthographic ? "Far Clip" : "Effect Range", &camera.FarClip, 1.0f, 0.01f,
                                    1000000.0f);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Perspective projection uses an infinite far plane (Reverse-Z).");
        }
        camera.NearClip = max(0.001f, camera.NearClip);
        camera.FarClip = max(camera.NearClip + 0.001f, camera.FarClip);

        int lockTarget;
        if (camera.LockOnTarget == g_kINVALID_ENTITY)
        {
            lockTarget = -1;
        }
        else
        {
            lockTarget = static_cast<int>(camera.LockOnTarget);
        }
        if (ImGui::InputInt(EditorProps::RowLabel("追従Entity ID (-1=なし)").c_str(), &lockTarget))
        {
            if (lockTarget < 0)
            {
                camera.LockOnTarget = g_kINVALID_ENTITY;
            }
            else
            {
                camera.LockOnTarget = static_cast<EntityID>(lockTarget);
            }
            changed = true;
        }
        changed |= EditorProps::DragFloat3("追従オフセット", &camera.LockOnOffset.x, 0.01f);
        changed |= EditorProps::Checkbox("ポストプロセス有効", &camera.EnablePostProcess);
        ImGui::SetItemTooltip("オフにすると、カラーフィルター・ポストマテリアル・トーンマッピング・ブルーム・\n"
                              "レンズフレア・ビネット・色収差・フィルムグレイン・自動露出・モーションブラー・\n"
                              "被写界深度を含むすべてのポストプロセスエフェクトを無効化します。");

        const bool hasPostProcess = ComponentManager::HasComponent<PostProcessComponent>(entity);
        PostProcessComponent* postProcess = nullptr;
        if (hasPostProcess)
        {
            postProcess = &ComponentManager::GetComponentUnchecked<PostProcessComponent>(entity);
        }

        ImGui::BeginDisabled(!camera.EnablePostProcess);
        DrawGlobalPostProcessSettings(hasPostProcess, postProcess, changed);
        ImGui::EndDisabled();

        if (ComponentManager::HasComponent<MoveComponent>(entity))
        {
            auto& move = ComponentManager::GetComponentUnchecked<MoveComponent>(entity);
            changed |= EditorProps::Checkbox("移動可能", &move.CanMove);
            changed |= EditorProps::DragFloat("移動速度", &move.Speed, 0.01f, 0.0f, 1000.0f);
            changed |= EditorProps::DragFloat("回転速度", &move.RotationSpeed, 0.001f, 0.0f, 100.0f);
        }
        ImGui::TextWrapped("EditorCamera: 右ドラッグ + WASDQE、Shiftで高速移動");
        if (changed)
        {
            BeginUndoCapture(entity, before);
        }
    }

    if (ComponentManager::HasComponent<NiagaraComponent>(entity))
    {
        const auto before = CaptureEntity(entity);
        if (NiagaraScene::DrawInspector(entity))
        {
            BeginUndoCapture(entity, before);
        }
    }

    if (ComponentManager::HasComponent<ScriptComponent>(entity) &&
        DrawRemovableComponentHeader(entity, ComponentType::SCRIPT, "UNA Script / スクリプト"))
    {
        const EntitySnapshot before = CaptureEntity(entity);
        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        ScriptSystem::EnsureCompiled(entity, script, false);
        bool changed = false;

        changed |= EditorProps::Checkbox("有効", &script.Enabled);

        const bool isBlueprint =
            !script.AssetPath.empty() && ScriptSystem::IsUnaBlueprintPath(filesystem::u8path(script.AssetPath));
        if (isBlueprint)
        {
            if (ImGui::Button("ブループリントエディターで開く", ImVec2(-1.0f, 30.0f)))
            {
                UnaBlueprintWindow::OpenFile(filesystem::u8path(script.AssetPath));
            }
            ImGui::SetItemTooltip("ノードで組み立てる UNA Blueprint エディターを開きます");
        }
        else
        {
            if (ImGui::Button("UNA Code Space で開く", ImVec2(-1.0f, 30.0f)))
            {
                OpenEntityInUnaCodeSpace(entity);
            }
            ImGui::SetItemTooltip("シンタックスハイライト・エンジンAPI予測変換付きの専用コードエディターを開きます");
        }
        if (!isBlueprint && script.SyncWithAsset && !script.AssetPath.empty())
        {
            if (ImGui::Button("Visual Studio で開く", ImVec2(-1.0f, 0.0f)))
            {
                UnaCodeSpaceWindow::OpenInVisualStudio(filesystem::u8path(script.AssetPath));
            }
            ImGui::SetItemTooltip("このスクリプトの .una を Visual Studio 2026 で開きます。保存すると自動で読み込み直します");
        }

        // Compile & runtime status summary
        if (script.Runtime)
        {
            if (script.Runtime->HasCompileError)
            {
                ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.44f, 1.0f), "状態: コンパイルエラー (%zu 件)",
                                   script.Runtime->CompileDiagnostics.size());
                if (!script.Runtime->CompileDiagnostics.empty())
                {
                    const auto& firstDiag = script.Runtime->CompileDiagnostics.front();
                    ImGui::TextWrapped("行 %d: %s", firstDiag.Line, firstDiag.Message.c_str());
                }
            }
            else if (script.Runtime->HasRuntimeError)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.30f, 1.0f), "状態: 実行時エラー (行 %d)",
                                   script.Runtime->RuntimeErrorLine);
                ImGui::TextWrapped("%s", script.Runtime->RuntimeErrorMessage.c_str());
            }
            else if (script.Runtime->Program)
            {
                if (ProjectManager::IsPlaying())
                {
                    ImGui::TextColored(ImVec4(0.42f, 0.88f, 0.58f, 1.0f),
                                       "状態: 実行中 (OnUpdate %.2f us / %zu 命令)",
                                       script.Runtime->LastUpdateMicroseconds,
                                       script.Runtime->Program->Instructions.size());
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.42f, 0.88f, 0.58f, 1.0f),
                                       "状態: コンパイル正常 (%.2f ms / %zu 命令)",
                                       script.Runtime->LastCompileMilliseconds,
                                       script.Runtime->Program->Instructions.size());
                }
            }
        }

        // .una Asset File link & drag-drop target
        ImGui::SeparatorText("スクリプトファイル (.una / .unabp)");
        const string assetLabel =
            script.AssetPath.empty() ? "インラインコード（シーン内に保存）" : script.AssetPath;
        ImGui::TextWrapped("ソース: %s", assetLabel.c_str());

        if (ImGui::Button("ファイルを選択...##UnaChoose"))
        {
            filesystem::path chosenPath;
            if (ProceduralIO::OpenFileDialog(L"UNA Script / Blueprint (*.una;*.unabp)\0*.una;*.unabp\0", chosenPath))
            {
                string loadedCode;
                string loadError;
                if (ScriptSystem::LoadSourceFromFile(chosenPath, loadedCode, loadError))
                {
                    script.AssetPath = MakeRelativeAssetPath(chosenPath);
                    script.SyncWithAsset = true;
                    script.SourceCode = move(loadedCode);
                    ScriptSystem::EnsureCompiled(entity, script, true);
                    changed = true;
                }
                else
                {
                    AddLog("%s", loadError.c_str());
                }
            }
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
            {
                if (payload->Data && payload->DataSize > 0)
                {
                    const string droppedPath(static_cast<const char*>(payload->Data),
                                             strnlen_s(static_cast<const char*>(payload->Data), payload->DataSize));
                    const filesystem::path fsPath = filesystem::u8path(droppedPath);
                    if (ScriptSystem::IsScriptAssetPath(fsPath))
                    {
                        string loadedCode;
                        string loadError;
                        if (ScriptSystem::LoadSourceFromFile(fsPath, loadedCode, loadError))
                        {
                            script.AssetPath = MakeRelativeAssetPath(fsPath);
                            script.SyncWithAsset = true;
                            script.SourceCode = move(loadedCode);
                            ScriptSystem::EnsureCompiled(entity, script, true);
                            changed = true;
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        ImGui::SameLine();
        if (ImGui::Button(".una へ書き出し...##UnaExport"))
        {
            filesystem::path savePath;
            if (ProceduralIO::SaveFileDialog(L"UNA Script (*.una)\0*.una\0", L"una", L"NewScript.una", savePath))
            {
                string saveError;
                if (ScriptSystem::SaveSourceToFile(savePath, script.SourceCode, saveError))
                {
                    script.AssetPath = MakeRelativeAssetPath(savePath);
                    script.SyncWithAsset = true;
                    changed = true;
                }
                else
                {
                    AddLog("%s", saveError.c_str());
                }
            }
        }

        if (!script.AssetPath.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("リンク解除##UnaUnlink"))
            {
                script.AssetPath.clear();
                script.SyncWithAsset = false;
                changed = true;
            }
        }

        if (ImGui::Button("テンプレートを選択...##UnaInspectorTemplates"))
        {
            ImGui::OpenPopup("UnaInspectorTemplatePopup");
        }
        if (ImGui::BeginPopup("UnaInspectorTemplatePopup"))
        {
            for (const auto& tmpl : Una::ApiCatalog::GetTemplates())
            {
                if (ImGui::MenuItem(tmpl.Title.c_str()))
                {
                    script.SourceCode = tmpl.Code;
                    script.AssetPath.clear();
                    script.SyncWithAsset = false;
                    ScriptSystem::EnsureCompiled(entity, script, true);
                    changed = true;
                }
            }
            ImGui::EndPopup();
        }

        // Exposed @editable / public properties
        if (script.Runtime && script.Runtime->Program && !script.Runtime->Program->EditableProperties.empty())
        {
            ImGui::SeparatorText("スクリプト公開プロパティ (@editable / public)");
            const auto& editableProps = script.Runtime->Program->EditableProperties;
            ScriptSystem::SyncEditablePropertyEntries(script, *script.Runtime->Program);

            for (size_t propIdx = 0; propIdx < editableProps.size() && propIdx < script.Properties.size(); ++propIdx)
            {
                const auto& meta = editableProps[propIdx];
                if (!meta.Header.empty())
                {
                    ImGui::SeparatorText(meta.Header.c_str());
                }
                auto& val = script.Properties[propIdx];
                bool propChanged = false;

                ImGui::PushID(static_cast<int>(propIdx));
                switch (meta.Type)
                {
                    case Una::ValueType::Bool:
                        propChanged |= ImGui::Checkbox(EditorProps::RowLabel(meta.Name.c_str()).c_str(), &val.BoolValue);
                        break;

                    case Una::ValueType::Int:
                    {
                        int iv = val.IntValue;
                        if (!meta.EnumMembers.empty()) // enum 型の変数は項目名から選ぶ
                        {
                            const auto current =
                                std::find_if(meta.EnumMembers.begin(), meta.EnumMembers.end(),
                                             [iv](const auto& member) { return member.second == iv; });
                            const std::string shown =
                                current != meta.EnumMembers.end() ? current->first : std::to_string(iv);
                            if (ImGui::BeginCombo(EditorProps::RowLabel(meta.Name.c_str()).c_str(), shown.c_str()))
                            {
                                for (const auto& [name, value] : meta.EnumMembers)
                                {
                                    if (ImGui::Selectable(name.c_str(), value == iv))
                                    {
                                        val.IntValue = value;
                                        propChanged = true;
                                    }
                                }
                                ImGui::EndCombo();
                            }
                        }
                        else if (meta.HasRange)
                        {
                            if (ImGui::SliderInt(EditorProps::RowLabel(meta.Name.c_str()).c_str(), &iv,
                                                 static_cast<int>(meta.MinValue), static_cast<int>(meta.MaxValue)))
                            {
                                val.IntValue = iv;
                                propChanged = true;
                            }
                        }
                        else if (ImGui::DragInt(EditorProps::RowLabel(meta.Name.c_str()).c_str(), &iv, 1.0f))
                        {
                            val.IntValue = iv;
                            propChanged = true;
                        }
                        break;
                    }

                    case Una::ValueType::Float:
                        if (meta.HasRange)
                        {
                            propChanged |= ImGui::SliderFloat(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                              &val.VectorValue.x, meta.MinValue, meta.MaxValue, "%.3f");
                        }
                        else
                        {
                            propChanged |= ImGui::DragFloat(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                            &val.VectorValue.x, 0.05f, 0.0f, 0.0f, "%.3f");
                        }
                        break;

                    case Una::ValueType::Float2:
                        propChanged |= ImGui::DragFloat2(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                         &val.VectorValue.x, 0.05f);
                        break;

                    case Una::ValueType::Float3:
                        if (meta.IsColor)
                        {
                            propChanged |= ImGui::ColorEdit3(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                             &val.VectorValue.x);
                        }
                        else
                        {
                            propChanged |= ImGui::DragFloat3(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                             &val.VectorValue.x, 0.05f);
                        }
                        break;

                    case Una::ValueType::Float4:
                        if (meta.IsColor)
                        {
                            propChanged |= ImGui::ColorEdit4(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                             &val.VectorValue.x);
                        }
                        else
                        {
                            propChanged |= ImGui::DragFloat4(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                                             &val.VectorValue.x, 0.05f);
                        }
                        break;

                    case Una::ValueType::String:
                    {
                        char textBuf[512]{};
                        strncpy_s(textBuf, val.StringValue.c_str(), _TRUNCATE);
                        if (ImGui::InputText(EditorProps::RowLabel(meta.Name.c_str()).c_str(), textBuf,
                                             IM_ARRAYSIZE(textBuf)))
                        {
                            val.StringValue = textBuf;
                            propChanged = true;
                        }
                        break;
                    }

                    case Una::ValueType::Entity:
                    {
                        string currentEntLabel = "なし (null)";
                        if (val.EntityValue != g_kINVALID_ENTITY && Registry::IsAlive(val.EntityValue))
                        {
                            currentEntLabel = World::GetEntityName(val.EntityValue) + " (#" +
                                              to_string(val.EntityValue) + ")";
                        }
                        if (ImGui::BeginCombo(EditorProps::RowLabel(meta.Name.c_str()).c_str(),
                                              currentEntLabel.c_str()))
                        {
                            if (ImGui::Selectable("なし (null)", val.EntityValue == g_kINVALID_ENTITY))
                            {
                                val.EntityValue = g_kINVALID_ENTITY;
                                propChanged = true;
                            }
                            const auto& allEntities = Registry::GetEntities();
                            for (EntityID candidate = 0; candidate < static_cast<EntityID>(allEntities.size());
                                 ++candidate)
                            {
                                if (!allEntities[candidate].IsAlive)
                                {
                                    continue;
                                }
                                const string cLabel =
                                    World::GetEntityName(candidate) + " (#" + to_string(candidate) + ")";
                                if (ImGui::Selectable(cLabel.c_str(), val.EntityValue == candidate))
                                {
                                    val.EntityValue = candidate;
                                    propChanged = true;
                                }
                            }
                            ImGui::EndCombo();
                        }
                        break;
                    }

                    default:
                        break;
                }
                ImGui::PopID();

                if (propChanged)
                {
                    Una::VirtualMachine::ApplyPropertyOverrides(*script.Runtime, script.Properties);
                    changed = true;
                }
            }
        }

        // Inline quick code preview & edit
        if (ImGui::TreeNode("クイックコード編集"))
        {
            if (script.SourceCode.capacity() < 2048)
            {
                script.SourceCode.reserve(2048);
            }
            const auto inlineResizeCallback = [](ImGuiInputTextCallbackData* cbData) -> int {
                if (cbData->EventFlag == ImGuiInputTextFlags_CallbackResize)
                {
                    auto* str = static_cast<string*>(cbData->UserData);
                    str->resize(static_cast<size_t>(cbData->BufTextLen));
                    cbData->Buf = str->data();
                }
                return 0;
            };
            if (ImGui::InputTextMultiline("##UnaInlineQuickEdit", script.SourceCode.data(),
                                          script.SourceCode.capacity() + 1, ImVec2(-1.0f, 180.0f),
                                          ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_AllowTabInput,
                                          inlineResizeCallback, &script.SourceCode))
            {
                ++script.Revision;
                ScriptSystem::EnsureCompiled(entity, script, false);
                changed = true;
            }
            ImGui::TreePop();
        }

        if (changed)
        {
            ++script.Revision;
            BeginUndoCapture(entity, before);
        }
    }

    if (ComponentManager::HasComponent<TimelineComponent>(entity) &&
        DrawRemovableComponentHeader(entity, ComponentType::TIMELINE, "Timeline"))
    {
        const EntitySnapshot before = CaptureEntity(entity);
        auto& timeline = ComponentManager::GetComponentUnchecked<TimelineComponent>(entity);
        bool changed = false;
        bool evaluate = false;

        char musicPath[1024]{};
        strncpy_s(musicPath, timeline.MusicPath.c_str(), _TRUNCATE);
        if (ImGui::InputText(EditorProps::RowLabel("LiveDirector / 曲 (PCM16・float32 WAV)").c_str(), musicPath, IM_ARRAYSIZE(musicPath)))
        {
            timeline.MusicPath = musicPath;
            timeline.MusicDuration = 0.0f;
            timeline.SeekRequested = true;
            changed = true;
        }
        changed |= EditorProps::DragFloat("曲の開始位置 (秒)", &timeline.MusicOffset, 0.01f, 0.0f, 36000.0f);
        changed |= EditorProps::SliderFloat("曲の音量", &timeline.MusicVolume, 0.0f, 2.0f);
        changed |= EditorProps::DragFloat("BPM", &timeline.BeatsPerMinute, 0.1f, 1.0f, 1000.0f);
        changed |= EditorProps::DragFloat("先頭ビート (秒)", &timeline.BeatOffset, 0.01f);
        ImGui::Text("Beat %.2f", (timeline.CurrentTime - timeline.BeatOffset) * timeline.BeatsPerMinute / 60.0f);
        ImGui::Text("Time %.3f / %.3f s", timeline.CurrentTime, timeline.Duration);
        if (!timeline.PlaybackError.empty())
        {
            ImGui::TextWrapped("%s", timeline.PlaybackError.c_str());
        }
        if (!timeline.MusicPath.empty())
        {
            ImGui::TextWrapped("曲の再生位置に同期します。エディターのPlayで開始してください。再生速度は1倍です。");
        }
        changed |= EditorProps::DragFloat("長さ (秒)", &timeline.Duration, 0.1f, 0.01f, 36000.0f);
        ImGui::BeginDisabled(!timeline.MusicPath.empty());
        changed |= EditorProps::DragFloat("再生速度", &timeline.Speed, 0.01f, -100.0f, 100.0f);
        ImGui::EndDisabled();
        changed |= EditorProps::Checkbox("開始時に再生", &timeline.PlayOnAwake);
        changed |= EditorProps::Checkbox("ループ", &timeline.Loop);
        timeline.Duration = max(0.01f, timeline.Duration);

        const char* statusText8;
        if (timeline.IsPlaying)
        {
            statusText8 = "一時停止##Timeline";
        }
        else
        {
            statusText8 = "再生##Timeline";
        }
        if (ImGui::Button(statusText8))
        {
            const float end = timeline.MusicDuration > 0.0f
                                  ? min(timeline.Duration, max(0.0f, timeline.MusicDuration - timeline.MusicOffset))
                                  : timeline.Duration;
            if (!timeline.IsPlaying && timeline.CurrentTime >= end)
            {
                timeline.CurrentTime = 0.0f;
                timeline.SeekRequested = true;
            }
            timeline.IsPlaying = !timeline.IsPlaying;
        }
        ImGui::SameLine();
        if (ImGui::Button("停止##Timeline"))
        {
            timeline.IsPlaying = false;
            timeline.CurrentTime = 0.0f;
            timeline.SeekRequested = true;
            evaluate = true;
        }
        if (EditorProps::SliderFloat("再生ヘッド", &timeline.CurrentTime, 0.0f, timeline.Duration, "%.3f 秒"))
        {
            timeline.IsPlaying = false;
            timeline.SeekRequested = true;
            evaluate = true;
        }

        auto editEntity = [](const char* label, EntityID& target) {
            int id = target == g_kINVALID_ENTITY ? -1 : static_cast<int>(target);
            if (!ImGui::InputInt(label, &id))
            {
                return false;
            }
            target = id < 0 ? g_kINVALID_ENTITY : static_cast<EntityID>(id);
            return true;
        };
        if (ImGui::TreeNode("ステージライト"))
        {
            if (ImGui::Button("4灯ムービングライトを作成"))
            {
                vector<EntitySnapshot> undo{before};
                StageLightGroup group;
                const auto origin = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position;
                for (int index = 0; index < 4; ++index)
                {
                    auto desc = Light::MakeDefaultDesc(LightType::Spot);
                    desc.Name = "Moving Spot " + to_string(index + 1);
                    desc.Position = {origin.x + (index - 1.5f) * 2.0f, origin.y + 4.0f, origin.z};
                    desc.Range = 20.0f;
                    desc.InnerAngle = 8.0f;
                    desc.OuterAngle = 14.0f;
                    desc.AffectsVolumetrics = true;
                    desc.VolumeDensity = group.BeamDensity;
                    const EntityID spot = Light::Create(desc);
                    SceneHierarchy::SetParent(spot, entity);
                    group.Fixtures.push_back({spot, index * 0.25f});
                    EntitySnapshot missing{};
                    missing.Entity = spot;
                    undo.push_back(missing);
                }
                timeline.LightGroups.push_back(move(group));
                PushUndoGroup(undo);
                evaluate = true;
            }
            ImGui::TextWrapped(
                "ルートをPrefabとして保存すると、灯体の参照・ビート設定も保存されます。キーのLightトラックはグループ設定を上書きします。");
            for (size_t index = 0; index < timeline.LightGroups.size();)
            {
                ImGui::PushID(static_cast<int>(index));
                auto& group = timeline.LightGroups[index];
                bool remove = false;
                if (ImGui::TreeNode("LightGroup", "ライトグループ %zu", index + 1))
                {
                    changed |= EditorProps::Checkbox("有効", &group.Enabled);
                    changed |= EditorProps::DragFloat("明るさ", &group.Intensity, 0.1f, 0.0f, 100000.0f);
                    changed |= EditorProps::ColorEdit3("色", &group.Color.x);
                    changed |= EditorProps::Checkbox("ビートごとに色切替", &group.AlternateOnBeat);
                    changed |= EditorProps::ColorEdit3("交互色", &group.AlternateColor.x);
                    changed |= EditorProps::SliderAngle("Pan", &group.Pan, -180, 180);
                    changed |= EditorProps::SliderAngle("Tilt", &group.Tilt, -90, 90);
                    changed |= EditorProps::SliderAngle("Pan振幅", &group.PanSweep, 0, 180);
                    changed |= EditorProps::SliderAngle("Tilt振幅", &group.TiltSweep, 0, 90);
                    changed |= EditorProps::DragFloat("首振り周期 (拍)", &group.SweepBeats, 0.1f, 0.01f, 128.0f);
                    changed |= EditorProps::DragFloat("ストロボ回数 / 拍 (0=無効)", &group.StrobesPerBeat, 0.1f, 0.0f, 32.0f);
                    changed |= EditorProps::SliderFloat("ストロボ点灯比率", &group.StrobeDuty, 0.0f, 1.0f);
                    changed |= EditorProps::DragFloat("ビーム密度", &group.BeamDensity, 0.01f, 0.0f, 3.0f);
                    for (size_t lightIndex = 0; lightIndex < group.Fixtures.size(); ++lightIndex)
                    {
                        ImGui::PushID(static_cast<int>(lightIndex));
                        changed |= editEntity("Spot Entity", group.Fixtures[lightIndex].Target);
                        changed |= EditorProps::DragFloat("位相 (周期)", &group.Fixtures[lightIndex].Phase, 0.01f);
                        ImGui::PopID();
                    }
                    if (ImGui::Button("既存ライトを追加"))
                    {
                        group.Fixtures.push_back({});
                        changed = true;
                    }
                    remove = ImGui::Button("グループ設定を削除");
                    ImGui::TreePop();
                }
                ImGui::PopID();
                if (remove)
                {
                    timeline.LightGroups.erase(timeline.LightGroups.begin() + index);
                    changed = true;
                }
                else
                {
                    ++index;
                }
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("LEDモニター・発光床"))
        {
            ImGui::TextWrapped(
                "画像連番を曲の時刻で再生します。同じ画像をRectライトの発光面に使い、周辺照明を連動します。連番名は0001.pngのように桁を揃えてください。");
            if (ImGui::Button("モニター設定を追加"))
            {
                timeline.Monitors.push_back({});
                changed = true;
            }
            for (size_t index = 0; index < timeline.Monitors.size();)
            {
                ImGui::PushID(static_cast<int>(index));
                auto& monitor = timeline.Monitors[index];
                bool remove = false;
                if (ImGui::TreeNode("Monitor", "モニター %zu", index + 1))
                {
                    changed |= editEntity("発光メッシュ Entity", monitor.Target);
                    changed |= editEntity("周辺照明 Rect Entity", monitor.SurroundLight);
                    changed |= EditorProps::DragFloat("FPS", &monitor.FramesPerSecond, 0.1f, 0.01f, 240.0f);
                    changed |= EditorProps::Checkbox("有効##Monitor", &monitor.Enabled);
                    changed |= EditorProps::DragFloat("開始 (秒)", &monitor.StartTime, 0.01f, 0.0f, timeline.Duration);
                    changed |= EditorProps::DragFloat("終了 (秒, 0=制限なし)", &monitor.EndTime, 0.01f, 0.0f, timeline.Duration);
                    changed |= EditorProps::DragFloat("オフセット (秒)", &monitor.Offset, 0.01f, 0.0f, 36000.0f);
                    changed |= EditorProps::DragFloat("発光強度", &monitor.EmissiveIntensity, 0.1f, 0.0f, 10000.0f);
                    changed |= EditorProps::DragFloat("周辺照明の強度", &monitor.LightIntensity, 0.1f, 0.0f, 100000.0f);
                    changed |= EditorProps::Checkbox("連番ループ", &monitor.Loop);
                    changed |= DrawLiveMonitorFrames(entity, index, monitor);
                    remove = ImGui::Button("モニター設定を削除");
                    ImGui::TreePop();
                }
                ImGui::PopID();
                if (remove)
                {
                    timeline.Monitors.erase(timeline.Monitors.begin() + index);
                    changed = true;
                }
                else
                {
                    ++index;
                }
            }
            ImGui::TreePop();
        }

        const char* propertyNames[] = {"Transform / Position",
                                       "Transform / Rotation",
                                       "Transform / Scale",
                                       "Camera / Target",
                                       "Camera / FOV",
                                       "Camera / Near Clip",
                                       "Camera / Far Clip",
                                       "Camera / Lock-on Offset",
                                       "PostProcess / Intensity",
                                       "Light / Intensity",
                                       "Light / Color",
                                       "Light / Direction",
                                       "Light / Range",
                                       "Light / Beam Density",
                                       "Bloom / Threshold",
                                       "Bloom / Soft Knee",
                                       "Bloom / Radius",
                                       "Fog / Density",
                                       "Fog / Color",
                                       "Animation / Time (seconds)",
                                       "Material / Emissive Intensity",
                                       "Material / Emissive Color",
                                       "Light / Spot Inner Angle",
                                       "Light / Spot Outer Angle",
                                       "Camera / Camera Cut"};
        if (ImGui::Button("+ Track"))
        {
            TimelineTrackData track{};
            track.Target = entity;
            track.Name = string("Track ") + to_string(timeline.Tracks.size() + 1);
            bool valid = false;
            track.DefaultValue =
                TimeLineSystem::ReadProperty(track.Target, track.Property, &valid, track.FogVolumeIndex);
            track.HasDefaultValue = valid;
            timeline.Tracks.push_back(move(track));
            changed = true;
        }

        for (size_t trackIndex = 0; trackIndex < timeline.Tracks.size();)
        {
            auto& track = timeline.Tracks[trackIndex];
            ImGui::PushID(static_cast<int>(trackIndex));
            bool removeTrack = false;
            if (ImGui::TreeNodeEx(
                    "TrackNode", ImGuiTreeNodeFlags_DefaultOpen, "%s  (%s)", track.Name.c_str(),
                    propertyNames[clamp(static_cast<int>(track.Property), 0, IM_ARRAYSIZE(propertyNames) - 1)]))
            {
                changed |= EditorProps::Checkbox("有効##Track", &track.Enabled);
                char trackName[128]{};
                strncpy_s(trackName, track.Name.c_str(), _TRUNCATE);
                if (ImGui::InputText(EditorProps::RowLabel("Track名").c_str(), trackName, IM_ARRAYSIZE(trackName)))
                {
                    track.Name = trackName;
                    changed = true;
                }
                int targetId;
                if (track.Target == g_kINVALID_ENTITY)
                {
                    targetId = -1;
                }
                else
                {
                    targetId = static_cast<int>(track.Target);
                }
                if (ImGui::InputInt(EditorProps::RowLabel("対象Entity ID").c_str(), &targetId))
                {
                    if (targetId < 0)
                    {
                        track.Target = g_kINVALID_ENTITY;
                    }
                    else
                    {
                        track.Target = static_cast<EntityID>(targetId);
                    }
                    bool valid = false;
                    track.DefaultValue =
                        TimeLineSystem::ReadProperty(track.Target, track.Property, &valid, track.FogVolumeIndex);
                    track.HasDefaultValue = valid;
                    changed = true;
                }
                int property = static_cast<int>(track.Property);
                if (track.Property == TimelineProperty::FogDensity || track.Property == TimelineProperty::FogColor)
                {
                    changed |= ImGui::InputInt(EditorProps::RowLabel("Fog Volume Index").c_str(), &track.FogVolumeIndex);
                }
                bool targetValid = false;
                TimeLineSystem::ReadProperty(track.Target, track.Property, &targetValid, track.FogVolumeIndex);
                if (!targetValid)
                {
                    ImGui::TextWrapped("対象EntityのComponent、またはFog Volume Indexを確認してください。");
                }
                if (ImGui::Combo(EditorProps::RowLabel("パラメーター").c_str(), &property, propertyNames, IM_ARRAYSIZE(propertyNames)))
                {
                    track.Property = static_cast<TimelineProperty>(clamp(property, 0, IM_ARRAYSIZE(propertyNames) - 1));
                    bool valid = false;
                    track.DefaultValue =
                        TimeLineSystem::ReadProperty(track.Target, track.Property, &valid, track.FogVolumeIndex);
                    track.HasDefaultValue = valid;
                    changed = true;
                }
                changed |= EditorProps::Checkbox("クリップ外は最寄りのキー値を保持", &track.HoldOutside);
                if (track.Property == TimelineProperty::AnimationTime &&
                    ComponentManager::HasComponent<AnimationModelComponent>(track.Target))
                {
                    changed |= DrawTimelineAnimations(entity, trackIndex, track);
                }
                if (ImGui::Button("+ Clip"))
                {
                    TimelineClipData clip{};
                    clip.Name = string("Clip ") + to_string(track.Clips.size() + 1);
                    clip.StartTime = timeline.CurrentTime;
                    clip.Duration = min(1.0f, max(0.01f, timeline.Duration - clip.StartTime));
                    bool valid = false;
                    const XMFLOAT4 value =
                        TimeLineSystem::ReadProperty(track.Target, track.Property, &valid, track.FogVolumeIndex);
                    if (valid)
                    {
                        clip.Keys.push_back({0.0f, value, TimelineInterpolation::Linear});
                        clip.Keys.push_back({clip.Duration, value, TimelineInterpolation::Linear});
                    }
                    track.Clips.push_back(move(clip));
                    changed = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Track削除"))
                {
                    removeTrack = true;
                }

                for (size_t clipIndex = 0; !removeTrack && clipIndex < track.Clips.size();)
                {
                    auto& clip = track.Clips[clipIndex];
                    ImGui::PushID(static_cast<int>(clipIndex));
                    bool removeClip = false;
                    if (ImGui::TreeNodeEx("ClipNode", ImGuiTreeNodeFlags_DefaultOpen, "%s  %.2f - %.2f 秒",
                                          clip.Name.c_str(), clip.StartTime, clip.StartTime + clip.Duration))
                    {
                        changed |= EditorProps::Checkbox("有効##Clip", &clip.Enabled);
                        char clipName[128]{};
                        strncpy_s(clipName, clip.Name.c_str(), _TRUNCATE);
                        if (ImGui::InputText(EditorProps::RowLabel("Clip名").c_str(), clipName, IM_ARRAYSIZE(clipName)))
                        {
                            clip.Name = clipName;
                            changed = true;
                        }
                        changed |= EditorProps::DragFloat("開始 (秒)", &clip.StartTime, 0.01f, 0.0f, timeline.Duration);
                        float endTime = clip.StartTime + clip.Duration;
                        if (EditorProps::DragFloat("終了 (秒)", &endTime, 0.01f, clip.StartTime + 0.001f, timeline.Duration))
                        {
                            clip.Duration = endTime - clip.StartTime;
                            changed = true;
                        }
                        clip.StartTime = clamp(clip.StartTime, 0.0f, timeline.Duration);
                        clip.Duration = clamp(clip.Duration, 0.001f, max(0.001f, timeline.Duration - clip.StartTime));
                        changed |= EditorProps::DragFloat("Blend In", &clip.BlendIn, 0.01f, 0.0f, clip.Duration);
                        changed |= EditorProps::DragFloat("Blend Out", &clip.BlendOut, 0.01f, 0.0f, clip.Duration);
                        clip.BlendIn = clamp(clip.BlendIn, 0.0f, clip.Duration);
                        clip.BlendOut = clamp(clip.BlendOut, 0.0f, clip.Duration);

                        if (ImGui::Button("+ Key (現在値)"))
                        {
                            bool valid = false;
                            const XMFLOAT4 value = TimeLineSystem::ReadProperty(track.Target, track.Property, &valid,
                                                                                track.FogVolumeIndex);
                            if (valid)
                            {
                                clip.Keys.push_back({clamp(timeline.CurrentTime - clip.StartTime, 0.0f, clip.Duration),
                                                     value, TimelineInterpolation::Linear});
                                sort(clip.Keys.begin(), clip.Keys.end(), [](const auto& a, const auto& b) {
                                    return a.Time < b.Time;
                                });
                                changed = true;
                            }
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Clip削除"))
                        {
                            removeClip = true;
                        }

                        for (size_t keyIndex = 0; !removeClip && keyIndex < clip.Keys.size();)
                        {
                            auto& key = clip.Keys[keyIndex];
                            ImGui::PushID(static_cast<int>(keyIndex));
                            bool removeKey = false;
                            if (ImGui::TreeNode("KeyNode", "Key %.3f 秒", key.Time))
                            {
                                changed |= EditorProps::DragFloat("時刻", &key.Time, 0.01f, 0.0f, clip.Duration);
                                key.Time = clamp(key.Time, 0.0f, clip.Duration);
                                const bool vectorProperty = track.Property == TimelineProperty::TransformPosition ||
                                                            track.Property == TimelineProperty::TransformRotation ||
                                                            track.Property == TimelineProperty::TransformScale ||
                                                            track.Property == TimelineProperty::CameraTarget ||
                                                            track.Property == TimelineProperty::CameraLockOnOffset ||
                                                            track.Property == TimelineProperty::LightDirection;
                                const bool colorProperty = track.Property == TimelineProperty::LightColor ||
                                                           track.Property == TimelineProperty::FogColor ||
                                                           track.Property == TimelineProperty::EmissiveColor;
                                if (colorProperty)
                                {
                                    changed |= EditorProps::ColorEdit3("色", &key.Value.x,
                                                                 ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                                }
                                else if (vectorProperty)
                                {
                                    changed |= EditorProps::DragFloat3("値", &key.Value.x, 0.01f);
                                }
                                else
                                {
                                    changed |= EditorProps::DragFloat("値", &key.Value.x, 0.01f);
                                }
                                const char* easing[] = {"Step", "Linear", "Ease In", "Ease Out", "Ease In Out",
                                                        "Cubic Bezier"};
                                int interpolation = static_cast<int>(key.Interpolation);
                                if (ImGui::Combo(EditorProps::RowLabel("補間").c_str(), &interpolation, easing, IM_ARRAYSIZE(easing)))
                                {
                                    key.Interpolation = static_cast<TimelineInterpolation>(
                                        clamp(interpolation, 0, IM_ARRAYSIZE(easing) - 1));
                                    changed = true;
                                }
                                if (key.Interpolation == TimelineInterpolation::CubicBezier)
                                {
                                    changed |= EditorProps::DragFloat4("Bezier (x1 y1 x2 y2)", &key.Bezier.x, 0.01f);
                                    key.Bezier.x = clamp(key.Bezier.x, 0.0f, 1.0f);
                                    key.Bezier.z = clamp(key.Bezier.z, 0.0f, 1.0f);
                                }
                                if (ImGui::Button("Key削除"))
                                {
                                    removeKey = true;
                                }
                                ImGui::TreePop();
                            }
                            ImGui::PopID();
                            if (removeKey)
                            {
                                clip.Keys.erase(clip.Keys.begin() + keyIndex);
                                changed = true;
                            }
                            else
                            {
                                ++keyIndex;
                            }
                        }
                        if (changed)
                        {
                            sort(clip.Keys.begin(), clip.Keys.end(), [](const auto& a, const auto& b) {
                                return a.Time < b.Time;
                            });
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                    if (removeClip)
                    {
                        track.Clips.erase(track.Clips.begin() + clipIndex);
                        changed = true;
                    }
                    else
                    {
                        ++clipIndex;
                    }
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (removeTrack)
            {
                timeline.Tracks.erase(timeline.Tracks.begin() + trackIndex);
                changed = true;
            }
            else
            {
                ++trackIndex;
            }
        }

        if (changed)
        {
            BeginUndoCapture(entity, before);
        }
        if (evaluate || (!ProjectManager::IsSimulationRunning() && changed))
        {
            if (evaluate)
            {
                Camera::NotifyCut();
            }
            TimeLineSystem::EvaluateComponent(timeline);
        }
    }

    if (ComponentManager::HasComponent<PhysicsComponent>(entity) &&
        DrawRemovableComponentHeader(entity, ComponentType::PHYSICS, "Physics"))
    {
        const EntitySnapshot before = CaptureEntity(entity);
        auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
        bool changed = false;

        changed |= EditorProps::Checkbox("物理を使用", &physics.UsePhysics);
        const bool hasAnimationModel = ComponentManager::HasComponent<AnimationModelComponent>(entity);
        ImGui::BeginDisabled(!hasAnimationModel);
        changed |= EditorProps::Checkbox("PMXボーン物理を使用", &physics.UsePhysicsBone);
        ImGui::EndDisabled();
        if (!hasAnimationModel && physics.UsePhysicsBone)
        {
            physics.UsePhysicsBone = false;
            changed = true;
        }

        const char* engineNames[] = {"Bullet Physics", "Jolt Physics", "NVIDIA PhysX"};
        int engine = static_cast<int>(physics.UsePhysicsEngine);
        if (ImGui::Combo(EditorProps::RowLabel("物理エンジン").c_str(), &engine, engineNames, IM_ARRAYSIZE(engineNames)))
        {
            physics.UsePhysicsEngine = static_cast<PhysicsEngine>(clamp(engine, 0, 2));
            changed = true;
        }
        if (PhysicsSystem* physicsSystem = SystemManager::GetSystem<PhysicsSystem>())
        {
            const bool available = physicsSystem->IsBackendAvailable(physics.UsePhysicsEngine);
            ImGui::TextColored(available ? EditorPreferences::Success() : EditorPreferences::Error(), "%s",
                               available ? "利用可能" : "初期化失敗");
        }

        ImGui::SeparatorText("剛体");
        ImGui::TextUnformatted("当たり判定プリセット");
        auto applyColliderPreset = [&](PhysicsColliderRole role) {
            physics.UsePhysics = true;
            physics.UsePhysicsBone = false;
            physics.BodyType = PhysicsBodyType::Static;
            physics.ColliderRole = role;
            physics.UseGravity = false;
            XMFLOAT3 center{};
            XMFLOAT3 extents{};
            if (GetLocalAabb(entity, center, extents))
            {
                physics.ColliderCenter = center;
                physics.ColliderSize = {extents.x * 2.0f, extents.y * 2.0f, extents.z * 2.0f};
            }
            changed = true;
        };
        const char* presets[] = {"床", "壁", "障害物", "Mesh障害物"};
        const int preset = DrawInspectorButtonRow(presets, IM_ARRAYSIZE(presets));
        if (preset == 0)
        {
            applyColliderPreset(PhysicsColliderRole::Floor);
            physics.Shape = PhysicsShape::Box;
        }
        if (preset == 1)
        {
            applyColliderPreset(PhysicsColliderRole::Wall);
            physics.Shape = PhysicsShape::Box;
        }
        if (preset == 2)
        {
            applyColliderPreset(PhysicsColliderRole::Obstacle);
            physics.Shape = PhysicsShape::Box;
        }
        if (preset == 3)
        {
            applyColliderPreset(PhysicsColliderRole::Obstacle);
            physics.Shape = PhysicsShape::Mesh;
        }
        const char* colliderRoles[] = {"Default", "Floor", "Wall", "Obstacle"};
        int colliderRole = static_cast<int>(physics.ColliderRole);
        if (ImGui::Combo(EditorProps::RowLabel("Collider Role").c_str(), &colliderRole, colliderRoles, IM_ARRAYSIZE(colliderRoles)))
        {
            physics.ColliderRole = static_cast<PhysicsColliderRole>(clamp(colliderRole, 0, 3));
            changed = true;
        }
        const char* bodyTypes[] = {"Static", "Dynamic", "Kinematic"};
        int bodyType = static_cast<int>(physics.BodyType);
        if (ImGui::Combo(EditorProps::RowLabel("Body Type").c_str(), &bodyType, bodyTypes, IM_ARRAYSIZE(bodyTypes)))
        {
            physics.BodyType = static_cast<PhysicsBodyType>(clamp(bodyType, 0, 2));
            changed = true;
        }
        const char* shapes[] = {"Box", "Sphere", "Capsule", "Mesh (Convex)"};
        int shape = static_cast<int>(physics.Shape);
        if (ImGui::Combo(EditorProps::RowLabel("Collider Shape").c_str(), &shape, shapes, IM_ARRAYSIZE(shapes)))
        {
            physics.Shape = static_cast<PhysicsShape>(clamp(shape, 0, 3));
            changed = true;
        }
        if (physics.Shape == PhysicsShape::Mesh)
        {
            const auto source = GetColliderMeshSource(entity);
            if (physics.UsePhysicsEngine == PhysicsEngine::PhysX || source.Meshes.empty())
            {
                ImGui::TextWrapped("現在の判定は Collider Size の Box です（PhysX または CPU メッシュなし）。");
            }
            else
            {
                ImGui::TextWrapped("メッシュ頂点から凸形状を生成します。選択中の水色の線は元のメッシュです。");
            }
            if (physics.BodyType == PhysicsBodyType::Dynamic && physics.UsePhysicsEngine != PhysicsEngine::PhysX &&
                !source.Meshes.empty())
            {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(EditorPreferences::Warning(), "動的Meshは凸形状として扱われます。");
                ImGui::PopTextWrapPos();
            }
        }
        changed |= EditorProps::DragFloat3("Collider Center", &physics.ColliderCenter.x, 0.01f);
        changed |= EditorProps::DragFloat3("Collider Size", &physics.ColliderSize.x, 0.01f, 0.001f, 10000.0f);
        if (physics.Shape == PhysicsShape::Sphere)
        {
            changed |= EditorProps::DragFloat("Sphere Radius", &physics.SphereRadius, 0.01f, 0.001f, 10000.0f);
        }
        if (physics.Shape == PhysicsShape::Capsule)
        {
            changed |= EditorProps::DragFloat("Capsule Radius", &physics.CapsuleRadius, 0.01f, 0.001f, 10000.0f);
            changed |= EditorProps::DragFloat("Capsule Height", &physics.CapsuleHeight, 0.01f, 0.001f, 10000.0f);
        }
        changed |= EditorProps::DragFloat3("初速", &physics.Velocity.x, 0.01f);
        changed |= EditorProps::DragFloat3("初期角速度", &physics.AngularVelocity.x, 0.01f);
        changed |= EditorProps::DragFloat("質量", &physics.Mass, 0.01f, 0.0001f, 100000.0f);
        changed |= EditorProps::SliderFloat("摩擦", &physics.Friction, 0.0f, 2.0f);
        changed |= EditorProps::SliderFloat("反発", &physics.Restitution, 0.0f, 1.0f);
        changed |= EditorProps::SliderFloat("線形減衰", &physics.LinearDamping, 0.0f, 1.0f);
        changed |= EditorProps::SliderFloat("角減衰", &physics.AngularDamping, 0.0f, 1.0f);
        changed |= EditorProps::Checkbox("重力を使用", &physics.UseGravity);
        ImGui::BeginDisabled(!physics.UseGravity);
        changed |= EditorProps::DragFloat("重力倍率", &physics.GravityFactor, 0.01f, -10.0f, 10.0f);
        ImGui::EndDisabled();
        changed |= EditorProps::Checkbox("Continuous Collision Detection", &physics.EnableContinuousCollision);
        changed |= EditorProps::Checkbox("Sleepを許可", &physics.AllowSleeping);
        changed |= EditorProps::Checkbox("Is Trigger", &physics.IsTrigger);
        ImGui::SetItemTooltip("押し返さずに重なりだけを検出します。スクリプトの OnTriggerEnter / Stay / Exit が呼ばれます\n"
                              "（オフのときは OnCollisionEnter / Stay / Exit）。反応するのは、少なくとも片方が Dynamic の組です");

        if (hasAnimationModel)
        {
            ImGui::SeparatorText("PMXボーン");
            changed |= EditorProps::DragFloat("PMX 質量倍率", &physics.PmxMassScale, 0.01f, 0.001f, 100.0f);
            changed |= EditorProps::DragFloat("PMX 減衰倍率", &physics.PmxDampingScale, 0.01f, 0.0f, 100.0f);
            changed |= EditorProps::DragFloat("PMX バネ倍率", &physics.PmxStiffnessScale, 0.01f, 0.0f, 100.0f);
            changed |= EditorProps::DragFloat("PMX Collider倍率", &physics.PmxColliderScale, 0.01f, 0.001f, 100.0f);
        }

        int collisionLayer = physics.CollisionLayer;
        int collisionMask = physics.CollisionMask;
        ImGui::SeparatorText("Collision Filter");
        if (ImGui::InputInt(EditorProps::RowLabel("Collision Layer").c_str(), &collisionLayer))
        {
            physics.CollisionLayer = static_cast<uint16_t>(clamp(collisionLayer, 0, 15));
            changed = true;
        }
        if (ImGui::InputInt(EditorProps::RowLabel("Collision Mask").c_str(), &collisionMask))
        {
            physics.CollisionMask = static_cast<uint16_t>(clamp(collisionMask, 0, 65535));
            changed = true;
        }

        if (changed)
        {
            ++physics.SettingsRevision;
            BeginUndoCapture(entity, before);
        }
    }

    if (ComponentManager::HasComponent<LODComponent>(entity) &&
        DrawRemovableComponentHeader(entity, ComponentType::LOD, "LOD"))
    {
        const EntitySnapshot before = CaptureEntity(entity);
        auto& lod = ComponentManager::GetComponentUnchecked<LODComponent>(entity);
        bool changed = EditorProps::Checkbox("GPU LODを使用", &lod.UseLOD);
        changed |= EditorProps::DragFloat("LOD1距離", &lod.Lod1Distance, 0.25f, 0.0f, 100000.0f, "%.2f");
        changed |= EditorProps::DragFloat("LOD2距離", &lod.Lod2Distance, 0.25f, 0.0f, 100000.0f, "%.2f");
        lod.Lod1Distance = max(0.0f, lod.Lod1Distance);
        lod.Lod2Distance = max(lod.Lod1Distance, lod.Lod2Distance);
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            ImGui::SeparatorText("インポスター");
            changed |= EditorProps::Checkbox("インポスターを使用", &lod.UseImpostor);
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("切替距離より遠いとき、多視点で焼いた板1枚で描きます。\n"
                                  "影・レイトレーシングは実メッシュのままです。\n"
                                  "有効にすると GPU Driven ではなく CPU インスタンス描画経路になります。");
            }
            ImGui::BeginDisabled(!lod.UseImpostor);
            changed |= EditorProps::DragFloat("切替距離", &lod.ImpostorDistance, 0.5f, 0.0f, 100000.0f, "%.1f m");
            lod.ImpostorDistance = max(0.0f, lod.ImpostorDistance);
            int framesIndex = lod.ImpostorFrames <= 4 ? 0 : (lod.ImpostorFrames <= 8 ? 1 : 2);
            if (ImGui::Combo(EditorProps::RowLabel("視点数").c_str(), &framesIndex,
                             "4 x 4 (軽量)\0"
                             "8 x 8 (標準)\0"
                             "16 x 16 (高品質)\0"))
            {
                lod.ImpostorFrames = framesIndex == 0 ? 4u : (framesIndex == 1 ? 8u : 16u);
                changed = true;
            }
            int resolutionIndex = lod.ImpostorResolution <= 512 ? 0 : (lod.ImpostorResolution <= 1024 ? 1 : 2);
            if (ImGui::Combo(EditorProps::RowLabel("アトラス解像度").c_str(), &resolutionIndex,
                             "512 (約 2.7 MB)\0"
                             "1024 (約 11 MB)\0"
                             "2048 (約 43 MB)\0"))
            {
                lod.ImpostorResolution = resolutionIndex == 0 ? 512u : (resolutionIndex == 1 ? 1024u : 2048u);
                changed = true;
            }
            changed |= EditorProps::Checkbox("上半球のみ (地面に立つ物)", &lod.ImpostorHemisphere);
            const char* stateText = "未生成（切替距離を超えると生成）";
            switch (ImpostorRenderer::QueryState(entity))
            {
                case ImpostorRenderer::AtlasState::Pending:
                    stateText = "生成待ち";
                    break;
                case ImpostorRenderer::AtlasState::Ready:
                    stateText = "生成済み";
                    break;
                case ImpostorRenderer::AtlasState::Failed:
                    stateText = "生成失敗（メッシュで描画）";
                    break;
                default:
                    break;
            }
            ImGui::TextWrapped("状態: %s", stateText);
            if (ImGui::Button("再ベイク"))
            {
                if (StaticModelResource* impostorModel = ModelManager::GetStaticModel(
                        ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId))
                {
                    ImpostorRenderer::InvalidateModel(impostorModel);
                }
            }
            ImGui::EndDisabled();

            auto& impostorSettings = ImpostorRenderer::GetSettings();
            if (ImGui::TreeNode("インポスター全体設定"))
            {
                EditorProps::Checkbox("インポスター描画を有効化", &impostorSettings.Enabled);
                EditorProps::SliderFloat("被覆率しきい値", &impostorSettings.AlphaCutoff, 0.05f, 0.95f, "%.2f");
                EditorProps::SliderFloat("Mip バイアス", &impostorSettings.MipBias, -1.0f, 2.0f, "%.2f");
                const auto stats = ImpostorRenderer::GetStatistics();
                ImGui::TextWrapped("アトラス: %u 生成済み / %u 待ち / %u 失敗", stats.ReadyAtlases, stats.PendingAtlases,
                                   stats.FailedAtlases);
                ImGui::Text("VRAM: %.1f MB", static_cast<double>(stats.AtlasBytes) / (1024.0 * 1024.0));
                ImGui::TextWrapped("描画: %u インスタンス / %u ドローコール", stats.DrawnInstances, stats.DrawCalls);
                if (ImGui::Button("全アトラスを再生成"))
                {
                    ImpostorRenderer::InvalidateAll();
                }
                ImGui::TreePop();
            }
        }
        ImGui::SeparatorText("LOD メタデータ");
        changed |= EditorProps::Checkbox("Use asset LOD metadata", &lod.UseAssetSettings);
        StaticModelResource* lodModel =
            ComponentManager::HasComponent<StaticModelComponent>(entity)
                ? ModelManager::GetStaticModel(
                      ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId)
                : nullptr;
        if (lod.UseAssetSettings && lodModel)
        {
            lod.ScreenLOD = lodModel->GetLODMetadata();
        }
        bool screenChanged = false;
        int lodCount = int(lod.ScreenLOD.Count);
        if (EditorProps::SliderInt("LOD Count", &lodCount, 1, 8))
        {
            lod.ScreenLOD.Count = uint32_t(lodCount);
            screenChanged = true;
        }
        screenChanged |= EditorProps::SliderFloat("LOD Hysteresis", &lod.ScreenLOD.Hysteresis, 0, 0.5f);
        for (uint32_t level = 0; level < lod.ScreenLOD.Count; ++level)
        {
            ImGui::PushID(int(level));
            ImGui::Text("LOD%u", level);
            const float maximum = level == 0 ? 1.0f : lod.ScreenLOD.Thresholds[level - 1];
            if (lod.ScreenLOD.Thresholds[level] > maximum)
            {
                lod.ScreenLOD.Thresholds[level] = maximum;
                screenChanged = true;
            }
            screenChanged |=
                EditorProps::SliderFloat("Screen Height Threshold", &lod.ScreenLOD.Thresholds[level], 0, maximum);
            if (level > 0)
            {
                char path[260]{};
                strncpy_s(path, lod.ScreenLOD.MeshPaths[level].c_str(), _TRUNCATE);
                if (ImGui::InputText(EditorProps::RowLabel("Mesh asset (Enter to apply)").c_str(), path, sizeof(path),
                                     ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    lod.ScreenLOD.MeshPaths[level] = path;
                    screenChanged = true;
                }
            }
            ImGui::PopID();
        }
        if (screenChanged)
        {
            lod.UseAssetSettings = false;
            changed = true;
        }
        if (lodModel)
        {
            auto notifyAssetUsers = [&]() {
                for (uint32_t id = 0; id < Registry::GetEntities().size(); ++id)
                {
                    if (Registry::IsAlive(id) && ComponentManager::HasComponent<StaticModelComponent>(id) &&
                        ComponentManager::GetComponentUnchecked<StaticModelComponent>(id).ModelId ==
                            ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId)
                    {
                        GpuSceneChanges::Notify(id);
                    }
                }
            };
            const char* lodActions[] = {"Save LOD asset metadata", "Reload LOD asset metadata"};
            const int lodAction = DrawInspectorButtonRow(lodActions, IM_ARRAYSIZE(lodActions));
            if (lodAction == 0 && Visibility::ValidLOD(lod.ScreenLOD))
            {
                ofstream file(lodModel->GetSourcePath() + ".lod");
                if (Visibility::SaveLOD(file, lod.ScreenLOD))
                {
                    lodModel->SetLODMetadata(lod.ScreenLOD);
                    lod.UseAssetSettings = true;
                    changed = true;
                    notifyAssetUsers();
                }
                else
                {
                    Debug::Log("LOD metadata save failed\n");
                }
            }
            if (lodAction == 1)
            {
                ifstream file(lodModel->GetSourcePath() + ".lod");
                if (Visibility::LoadLOD(file, lod.ScreenLOD))
                {
                    lodModel->SetLODMetadata(lod.ScreenLOD);
                    lod.UseAssetSettings = true;
                    changed = true;
                    notifyAssetUsers();
                }
            }
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("Metadata: %s.lod", lodModel->GetSourcePath().c_str());
            ImGui::PopTextWrapPos();
        }
        if (changed)
        {
            GpuSceneChanges::Notify(entity);
            BeginUndoCapture(entity, before);
        }
    }

    if (ComponentManager::HasComponent<SpriteComponent>(entity) && EditorWidgets::InspectorSection("スプライト"))
    {
        auto& sprite = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity);
        EditorProps::Checkbox("3D", &sprite.Is3D);
        EditorProps::Checkbox("UV変換", &sprite.UseUvTransform);
        EditorProps::DragFloat2("UVオフセット", &sprite.UvOffset.x, 0.001f);
        EditorProps::DragFloat2("UVスケール", &sprite.UvScale.x, 0.001f);
        EditorProps::Checkbox("ポストプロセス使用", &sprite.UsePostProcess);
    }
}








