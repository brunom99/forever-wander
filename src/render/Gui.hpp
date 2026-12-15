#pragma once
#include <vulkan/vulkan.h>

union SDL_Event;
struct SDL_Window;

namespace wow {

class VulkanContext;

// Dear ImGui branché sur SDL3 + Vulkan (rendu dynamique, dans la même passe que la scène).
class Gui {
public:
    Gui(SDL_Window* window, VulkanContext& context);
    ~Gui();
    Gui(const Gui&) = delete;
    Gui& operator=(const Gui&) = delete;

    void processEvent(const SDL_Event& event);
    void newFrame();
    void render(VkCommandBuffer cmd);

    bool wantsMouse() const;
    bool wantsKeyboard() const;

private:
    VkFormat colorFormat_;
};

} // namespace wow
