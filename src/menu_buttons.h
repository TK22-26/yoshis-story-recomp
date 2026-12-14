#pragma once

#include "launcher.h"
#include "imgui.h"

namespace overlay {
// A driver may report the bottom button as A even when the pad says B.
// Match the active device, including in Automatic mode. Capture and gameplay
// always use the original SDL button.
inline std::string device_key(const std::vector<input::ControllerDevice>& devices, SDL_JoystickID id) {
    for (const auto& device : devices)
        if (device.id == id) return device.key;
    return {};
}

inline int button_label(int button, bool reversed) {
    if (reversed && button == SDL_CONTROLLER_BUTTON_A) return SDL_CONTROLLER_BUTTON_B;
    if (reversed && button == SDL_CONTROLLER_BUTTON_B) return SDL_CONTROLLER_BUTTON_A;
    return button;
}

inline int menu_button(const SDL_Event& event) {
    if (event.type != SDL_CONTROLLERBUTTONDOWN && event.type != SDL_CONTROLLERBUTTONUP)
        return SDL_CONTROLLER_BUTTON_INVALID;
    const int raw = event.cbutton.button;
    if (g_settings.reversed_ab.empty() || (raw != SDL_CONTROLLER_BUTTON_A && raw != SDL_CONTROLLER_BUTTON_B))
        return raw;
    const auto key = device_key(input_controllers(), event.cbutton.which);
    return button_label(raw, g_settings.reversed_ab.contains(key));
}

// Capture can consume the release of the button that started it. Toggling
// the label order can also redirect that release to the other ImGui key.
inline void release_menu_buttons() {
    ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
}

inline void set_reverse_ab(const std::string& key, bool reversed) {
    if (key.empty()) return;
    if (reversed) g_settings.reversed_ab.insert(key);
    else g_settings.reversed_ab.erase(key);
    release_menu_buttons();
}
} // namespace overlay
