#pragma once
// Draws ImGui windows offscreen with Vulkan and feeds them synthetic keyboard and mouse input.
#include "previewrenderer.h"
#include <filesystem>
#include <functional>
#include <imgui.h>
#include <string>

using namespace GeoTool;

class Ui
{
  public:
    std::filesystem::path Shots;

    Ui(VulkanDevice& device, uint32_t width, uint32_t height) : m_Device(device), m_Renderer(device)
    {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = {float(width), float(height)};
        io.DeltaTime = 1.0f / 30.0f;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontFromFileTTF("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 16);
        m_Target = device.CreateImage(width, height, VK_FORMAT_R8G8B8A8_UNORM,
                                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    }
    std::function<void()> Window;

    void Frame(int count = 1)
    {
        for (int i = 0; i < count; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
            Window();
            ImGui::Render();
            // Textures are uploaded when a frame is drawn, so every frame goes through the renderer.
            m_Renderer.RenderUi(ImGui::GetDrawData(), *m_Target, {0.04f, 0.04f, 0.05f, 1});
        }
    }
    void Key(ImGuiKey key, ImGuiKeyChord mods = 0)
    {
        ImGuiIO& io = ImGui::GetIO();
        const auto modifiers = [&](bool down) {
            if (mods & ImGuiMod_Ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, down);
            if (mods & ImGuiMod_Shift) io.AddKeyEvent(ImGuiMod_Shift, down);
            if (mods & ImGuiMod_Alt) io.AddKeyEvent(ImGuiMod_Alt, down);
        };
        modifiers(true);
        io.AddKeyEvent(key, true);
        Frame();
        io.AddKeyEvent(key, false);
        modifiers(false);
        Frame();
    }
    void Type(const std::string& text)
    {
        for (size_t i = 0; i < text.size();)
        {
            size_t next = i + 1;
            while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xc0) == 0x80) ++next;
            if (text[i] == '\n') Key(ImGuiKey_Enter);
            else ImGui::GetIO().AddInputCharactersUTF8(text.substr(i, next - i).c_str()), Frame();
            i = next;
        }
    }
    void MoveMouse(ImVec2 p) { ImGui::GetIO().AddMousePosEvent(p.x, p.y), Frame(); }
    void Click(ImVec2 p, int button = 0)
    {
        MoveMouse(p);
        ImGui::GetIO().AddMouseButtonEvent(button, true), Frame();
        ImGui::GetIO().AddMouseButtonEvent(button, false), Frame();
    }
    void Shot(const std::string& name)
    {
        if (!Shots.empty()) SavePng((Shots / (name + ".png")).string(), m_Target->Width, m_Target->Height, m_Device.ReadImage(*m_Target).data());
    }

  private:
    VulkanDevice& m_Device;
    PreviewRenderer m_Renderer;
    ImagePtr m_Target;
};
