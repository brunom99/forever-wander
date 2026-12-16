#include "render/Gui.hpp"

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <stdexcept>

#include "render/VulkanContext.hpp"

namespace wow {

Gui::Gui(SDL_Window* window, VulkanContext& context) : colorFormat_(context.swapchainFormat()) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().Alpha = 0.92f;
    io.Fonts->AddFontDefault();  // interface : la police par défaut, la première ajoutée
    scalableFont_ = io.Fonts->AddFontDefaultVector();

    if (!ImGui_ImplSDL3_InitForVulkan(window)) throw std::runtime_error("ImGui_ImplSDL3_InitForVulkan a échoué");

    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = context.instance();
    info.PhysicalDevice = context.physicalDevice();
    info.Device = context.device();
    info.QueueFamily = context.queueFamily();
    info.Queue = context.queue();
    info.DescriptorPoolSize = 16;
    info.MinImageCount = context.minImageCount();
    info.ImageCount = context.swapchainImageCount();
    info.UseDynamicRendering = true;
    auto& rendering = info.PipelineInfoMain.PipelineRenderingCreateInfo;
    rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &colorFormat_;
    rendering.depthAttachmentFormat = VulkanContext::kDepthFormat;  // dessiné dans la passe de la scène
    if (!ImGui_ImplVulkan_Init(&info)) throw std::runtime_error("ImGui_ImplVulkan_Init a échoué");
}

Gui::~Gui() {
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

void Gui::processEvent(const SDL_Event& event) { ImGui_ImplSDL3_ProcessEvent(&event); }

void Gui::newFrame() {
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
}

void Gui::render(VkCommandBuffer cmd) {
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

bool Gui::wantsMouse() const { return ImGui::GetIO().WantCaptureMouse; }
bool Gui::wantsKeyboard() const { return ImGui::GetIO().WantCaptureKeyboard; }

} // namespace wow
