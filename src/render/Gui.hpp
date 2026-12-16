#pragma once
#include <vulkan/vulkan.h>

union SDL_Event;
struct ImFont;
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
    // Police vectorielle (nette à toute taille) : textes agrandis, comme les noms des créatures.
    ImFont* scalableFont() const { return scalableFont_; }

private:
    VkFormat colorFormat_;
    ImFont* scalableFont_ = nullptr;
};

} // namespace wow
