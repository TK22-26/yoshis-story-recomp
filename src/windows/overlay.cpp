// The menu bar and settings share the game window and the RT64 inspector.
//
// Pattern copied from ThatGuyMcd/DKR-R runtime_ui.cpp attach/detach/draw: we
// construct our own RT64::Inspector, install it in app.presentQueue->inspector,
// and drive its newFrame/endFrame ourselves. RT64 only drives the Inspector
// itself when userConfig->developerMode is true (rt64_state.cpp:1653), which
// we keep off, so we have exclusive ownership of its ImGui frame.

#include "overlay.h"
#include "game_pause.h"
#include "settings_shortcut.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

#include <cstdlib>
#include "platform.h"

#include <SDL.h>
#include "imgui.h"
// Navigation focus and contextual Back use ImGui 1.90's internal API.
#include "imgui_internal.h"

#include "hle/rt64_application.h"
#include "hle/rt64_application_window.h"
#include "hle/rt64_present_queue.h"
#include "gui/rt64_inspector.h"

#include "launcher.h"
#include "menu_buttons.h"
#include "rom_setup.h"
#include "ui_style.h"
#include "settings_widgets.h"
#include "ui_images.h"
#include "imgui/imgui_impl_sdl2_custom.h"

namespace {

std::atomic<bool> g_visible{false};
std::mutex g_attach_mutex;
RT64::Application* g_app = nullptr; // Guarded by g_attach_mutex across attach, frames and teardown.
ui::Fonts g_menu_fonts;
settings_ui::Fonts g_overlay_fonts;
ui_images::AtlasImages g_overlay_images;
ImVec2 g_overlay_pos, g_overlay_size;
Uint64 g_game_last_frame = 0;
float g_menu_scale = 1.0f;

// Capture state for keyboard, button and signed axis rebinding.
enum class CaptureTarget { None, Keyboard, Controller };
CaptureTarget g_capture_target = CaptureTarget::None;
int g_capture_action_idx = -1;
input::AxisCapture g_axis_capture;
input::SettingsShortcut g_settings_shortcut;
std::atomic<bool> g_shortcut_blocks_input{false};
SDL_JoystickID g_navigation_controller = -1;
input::ControllerState g_navigation_state;
// Only implemented settings appear in the menu.
enum class Page { Display, Audio, Controls, About, Count };
int g_active = int(Page::Display); // Active settings tab on the SDL thread
int g_pending_msaa = -1;
int g_active_msaa = 0;
std::atomic<bool> g_focus_content{false};
std::atomic<bool> g_menu_open{false};
std::atomic<int> g_menu_visibility{-1}; // -1: automatic; F1 explicitly shows/hides
std::atomic<float> g_menu_height{24.0f};
std::atomic<int> g_page_request{-1};
std::atomic<bool> g_close_requested{false};
ImGuiContext* g_game_context = nullptr;
bool g_gamepad_hints = false;
struct ScopedContext {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit ScopedContext(ImGuiContext* context) { ImGui::SetCurrentContext(context); }
    ~ScopedContext() { ImGui::SetCurrentContext(previous); }
};
enum class Action { None, Restart, Quit, SelectRom, DataFolder, SaveFolder, TogglePause };
std::atomic<Action> g_menu_action{Action::None};
bool g_about_details = false;
bool g_saved = false;
bool g_save_failed = false;
YoshiSettings g_saved_settings;
Uint64 g_last_settings_save = 0;
settings_ui::Help g_help;
bool g_quit_confirmation = false;
bool g_cancel_quit = false;
constexpr const char* kQuitPopup = "##confirm-quit";

constexpr double kMultipliers[] = { 2, 3, 4, 5, 6, 8, 10 };
constexpr int kMultiplierCount = int(sizeof(kMultipliers) / sizeof(kMultipliers[0]));

int resolution_index(const YoshiSettings& s) {
    if (s.resolution == YoshiSettings::Native) return 0;
    if (s.resolution == YoshiSettings::Window) return 1;
    int best = 0;
    for (int i = 1; i < kMultiplierCount; i++) {
        if (std::fabs(kMultipliers[i] - s.multiplier) < std::fabs(kMultipliers[best] - s.multiplier)) best = i;
    }
    return 2 + best;
}

void set_resolution_index(YoshiSettings& s, int index) {
    if (index == 0) s.resolution = YoshiSettings::Native;
    else if (index == 1) s.resolution = YoshiSettings::Window;
    else {
        s.resolution = YoshiSettings::Manual;
        s.multiplier = kMultipliers[index - 2];
    }
}

// Translate a SDL game controller event to ImGui gamepad input. RT64's SDL2
// ImGui backend ignores controllers so the overlay feeds them in itself.
void feed_controller_to_imgui(const SDL_Event& e, int menuButton) {
    ImGuiIO& io = ImGui::GetIO();
    if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
        const bool down = e.type == SDL_CONTROLLERBUTTONDOWN;
        ImGuiKey key = ImGuiKey_None;
        switch (menuButton) {
            case SDL_CONTROLLER_BUTTON_A:              key = ImGuiKey_GamepadFaceDown; break;
            case SDL_CONTROLLER_BUTTON_B:              key = ImGuiKey_GamepadFaceRight; break;
            case SDL_CONTROLLER_BUTTON_X:              key = ImGuiKey_GamepadFaceLeft; break;
            case SDL_CONTROLLER_BUTTON_Y:              key = ImGuiKey_GamepadFaceUp; break;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:   key = ImGuiKey_GamepadL1; break;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:  key = ImGuiKey_GamepadR1; break;
            default: break;
        }
        if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
    }
    if (e.type != SDL_CONTROLLERBUTTONDOWN && e.type != SDL_CONTROLLERBUTTONUP &&
        e.type != SDL_CONTROLLERAXISMOTION) return;
    // ImGui 1.90 uses its LStick keys only to scroll, not to move focus. Merge
    // the physical stick and D-pad into navigation keys; releasing either must
    // not cancel a direction still held on the other.
    const auto& s = g_navigation_state;
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, s.buttons[SDL_CONTROLLER_BUTTON_DPAD_LEFT] || s.axes[SDL_CONTROLLER_AXIS_LEFTX] < -.3f);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, s.buttons[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] || s.axes[SDL_CONTROLLER_AXIS_LEFTX] > .3f);
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, s.buttons[SDL_CONTROLLER_BUTTON_DPAD_UP] || s.axes[SDL_CONTROLLER_AXIS_LEFTY] < -.3f);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, s.buttons[SDL_CONTROLLER_BUTTON_DPAD_DOWN] || s.axes[SDL_CONTROLLER_AXIS_LEFTY] > .3f);
}

void heading(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Spacing();
}

namespace sw = settings_ui;

void draw_controls_tab(sw::List& list) {
    const auto type = input_current_controller_type();
    const auto devices = input_controllers();
    const auto active = input_current_controller_id();
    const auto deviceKey = overlay::device_key(devices, active);
    bool reversed = g_settings.reversed_ab.contains(deviceKey);
    list.section("CONTROLLER");
    std::vector<const char*> choices{"Automatic"};
    int selected = g_settings.controller.empty() ? 0 : -1;
    for (const auto& d : devices) {
        choices.push_back(d.label.c_str());
        if (d.key == g_settings.controller) selected = int(choices.size()) - 1;
    }
    if (list.choice("##controller", {"Active controller",
            "Choose the controller used for the game and menus. Automatic picks an available controller.",
            "You can still use the keyboard and mouse."}, selected, choices.data(), int(choices.size()),
            selected < 0 ? "Disconnected" : nullptr)) {
        input_select_controller(selected > 0 ? devices[selected - 1].key : "");
        g_capture_target = CaptureTarget::None;
    }
    if (list.toggle("##reverse-ab", {"Reverse A/B",
            "Turn this on if B selects and A goes back. This swaps the menu actions and labels for this controller.",
            deviceKey.empty() ? "Connect a controller to change this." : "Your gameplay bindings stay the same."},
            reversed, !deviceKey.empty())) {
        overlay::set_reverse_ab(deviceKey, reversed);
        g_capture_target = CaptureTarget::None;
    }
    list.section("ANALOG STICK");
    list.range("##deadzone", {"Dead zone",
        "Set how far the stick must move before the game responds. Raise this if the stick drifts at rest.",
        "The default is 0.15."}, g_settings.bindings.deadzone, .5f, .01f, "%.2f");
    list.toggle("##invert-x", {"Invert horizontal", "Swap left and right on the analog stick during gameplay."},
                g_settings.bindings.invert_x);
    list.toggle("##invert-y", {"Invert vertical", "Swap up and down on the analog stick during gameplay."},
                g_settings.bindings.invert_y);

    const float table = list.w;
    float y = list.y + 10;
    const float actionW = table * .31f;
    const float cellW = (table - actionW - 10) / 2;
    const float kbX = actionW, padX = kbX + cellW + 10;
    sw::caption(4, y, "N64 ACTION", sw::Accent);
    sw::caption(kbX + 8, y, "KEYBOARD");
    sw::caption(padX + 8, y, "CONTROLLER");
    y += 23;
    const char *labels[] = {"A button",   "B button",   "Z trigger",  "Start",       "L shoulder",
                            "R shoulder", "C Up",       "C Down",     "C Left",      "C Right",
                            "D-pad Up",   "D-pad Down", "D-pad Left", "D-pad Right", "Stick Up",
                            "Stick Down", "Stick Left", "Stick Right"};
    for (int i = 0; i < int(N64Action::Count); i++) {
        if (i == 6 || i == 10 || i == 14) {
            sw::caption(4, y + 6, i == 6 ? "C BUTTONS" : i == 10 ? "D-PAD" : "ANALOG STICK", sw::Accent);
            y += 28;
        }
        ImGui::PushID(i);
        sw::n64_glyph(i, 4, y + 4);
        sw::text(41, y + 8, labels[i]);
        const bool kbCapture = g_capture_target == CaptureTarget::Keyboard && g_capture_action_idx == i;
        const int key = g_settings.bindings.actions[i].key;
        const char *keyName = key < 0 ? "Unbound" : SDL_GetScancodeName(SDL_Scancode(key));
        if (sw::button("key", kbCapture ? "Press a key..." : keyName, kbX, y + 3, cellW, 30, false,
                       kbCapture)) {
            g_capture_target = kbCapture ? CaptureTarget::None : CaptureTarget::Keyboard;
            overlay::release_menu_buttons();
            g_capture_action_idx = i;
        }
        list.describe({labels[i], kbCapture ? "Press a key to assign it to this action." :
                       "Select the keyboard binding and press the key you want to use.",
                       "Esc cancels the assignment."}, false, kbCapture);
        const bool capture = g_capture_target == CaptureTarget::Controller && g_capture_action_idx == i;
        const auto& binding = g_settings.bindings.actions[i];
        if (sw::button("pad", capture ? "Move / press input..." :
                       binding.btn < 0 && binding.axis < 0 ? "Unbound" : "",
                       padX, y + 3, cellW, 30, false, capture)) {
            g_capture_target = capture ? CaptureTarget::None : CaptureTarget::Controller;
            g_capture_action_idx = i;
            g_axis_capture.begin(input_current_controller_state());
            ImGui::GetIO().ClearInputKeys();
        }
        list.describe({labels[i], capture ? "Release any held inputs, then press a button or move a stick or trigger." :
                       "Select the controller binding, then press a button or move a stick or trigger to assign it.",
                       "Back or Esc cancels the assignment."}, false, capture);
        if (!capture && binding.axis >= 0) {
            const float axisX = padX + 8;
            sw::axis_glyph(binding.axis, type, axisX, y + 4);
            const bool vertical = binding.axis == SDL_CONTROLLER_AXIS_LEFTY || binding.axis == SDL_CONTROLLER_AXIS_RIGHTY;
            const char* dir = binding.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? "Left trigger" :
                binding.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT ? "Right trigger" :
                vertical ? (binding.axis_direction < 0 ? "Up" : "Down") :
                           (binding.axis_direction < 0 ? "Left" : "Right");
            sw::text(axisX + 40, y + 9, dir, sw::Secondary, sw::Type::Small);
            sw::text_right(padX + cellW - 7, y + 10, "AXIS", sw::Muted, sw::Type::Small);
        } else if (!capture && binding.btn >= 0) {
            sw::controller_glyph(overlay::button_label(binding.btn, reversed), type,
                                 padX + (cellW - 26) / 2, y + 5);
        }
        ImGui::PopID();
        y += 30 + sw::row_gap(6);
    }
    if (sw::button("##reset", "Reset controls to defaults", 0, y + 10, table, 40)) {
        input_bindings_reset_defaults(g_settings.bindings);
        g_capture_target = CaptureTarget::None;
    }
    list.describe({"Reset controls", "Restore all keyboard and controller bindings and analog stick settings.",
                   "This keeps your controller selection and Reverse A/B preference."});
}

void draw_audio_tab(sw::List& list) {
    list.section("GAME AUDIO");
    float volume = audio_get_volume() * 100;
    if (list.range("##volume", {"Master volume",
            "Adjust the music, sound effects and voices together. The game remembers the level you set.",
            "Mute keeps your volume setting."}, volume, 100, 1, "%.0f%%"))
        audio_set_volume(volume / 100);

    bool mute = audio_get_muted();
    if (list.toggle("##mute", {"Mute", "Silence all game audio. Turn mute off to return to your previous volume.",
                               "Press Ctrl+M during play to toggle mute."}, mute))
        audio_set_muted(mute);
}

void draw_display_tab(sw::List& list) {
    YoshiSettings& s = g_settings;
    const auto before = s;
    list.section("DISPLAY");
    const char* modes[] = {"Windowed", "Borderless window", "Borderless fullscreen"};
    int mode = int(s.window_mode());
    if (list.choice("##mode", {"Window mode",
            "Play in a resizable window, hide its borders, or fill the whole monitor.",
            "F11 or Alt+Enter switches between fullscreen and your last window mode."},
            mode, modes, IM_ARRAYSIZE(modes)))
        request_window_mode(WindowMode(mode));

    const char* resolutions[] = {"Native (320 x 240)", "Fit window", "2x (640 x 480)", "3x (960 x 720)",
        "4x (1280 x 960)", "5x (1600 x 1200)", "6x (1920 x 1440)", "8x (2560 x 1920)", "10x (3200 x 2400)"};
    int res = resolution_index(s);
    if (list.choice("##resolution", {"Resolution",
            "Set the size of the image the game renders. Fit window picks a whole multiple of the original 320 x 240.",
            "Higher resolutions sharpen 3D objects and use more GPU power."},
            res, resolutions, IM_ARRAYSIZE(resolutions))) {
        set_resolution_index(s, res);
        if (s.resolution == YoshiSettings::Native) s.ssaa = 1;
    }
    const bool fixed = s.resolution == YoshiSettings::Manual;
    const char* ssNames[] = {"Off", "2x", "3x", "4x", "5x"};
    int ss = fixed ? std::clamp(s.ssaa, 1, 5) - 1 : 0;
    if (list.choice("##ssaa", {"Supersampling",
            "Render at a larger size and shrink the image for smoother edges.",
            fixed ? "Higher multipliers can reduce performance." : "Choose a fixed resolution such as 3x to enable this."},
            ss, ssNames, IM_ARRAYSIZE(ssNames), fixed ? nullptr : "Needs fixed resolution", fixed))
        s.ssaa = ss + 1;

    list.section("IMAGE QUALITY");
    const char* aaNames[] = {"Off", "2x", "4x", "8x"};
    const int pending = g_pending_msaa < 0 ? s.msaa : g_pending_msaa;
    int aa = pending >= 8 ? 3 : pending >= 4 ? 2 : pending >= 2 ? 1 : 0;
    if (list.choice("##aa", {"Anti-aliasing",
            "Smooth jagged edges on 3D objects. Higher values use more graphics memory.",
            pending != g_active_msaa ? "Restart the game to apply this change." : "Changes take effect on the next launch."},
            aa, aaNames, IM_ARRAYSIZE(aaNames)))
        g_pending_msaa = aa ? 1 << aa : 0;

    const char* upNames[] = {"Original", "Scaled only", "All"};
    list.choice("##upscale", {"Upscale 2D",
        "Choose which sprites and backgrounds to draw at the higher resolution.",
        "Scaled only keeps unscaled artwork at its original size."}, s.upscale2D, upNames, IM_ARRAYSIZE(upNames));
    const char* filters[] = {"Nearest", "Linear", "Pixel scaling"};
    list.choice("##filter", {"Output filter",
        "Choose how the finished image fits the window. Nearest keeps hard edges. Linear softens pixels.",
        "Pixel scaling keeps pixels sharp while fitting the screen."}, s.filter, filters, IM_ARRAYSIZE(filters));

    list.section("EFFECTS");
    const char* crtNames[] = {"Off", "25%", "50%", "100%"};
    constexpr float strengths[] = {0, .25f, .5f, 1};
    int crt = 0;
    for (int i = 1; i < IM_ARRAYSIZE(strengths); i++)
        if (std::fabs(s.crt - strengths[i]) < std::fabs(s.crt - strengths[crt])) crt = i;
    if (list.choice("##crt", {"CRT filter",
            "Add scanlines to give the picture the look of an older television. Choose Off for a clean image.",
            "Press F10 during play to cycle through the strengths."}, crt, crtNames, IM_ARRAYSIZE(crtNames)))
        s.crt = strengths[crt];
    float crop = float(s.crop);
    if (list.range("##crop", {"Overscan crop",
            "Trim the edges of the picture to hide stray pixels from the original game.",
            "Set this to 0 to see the entire image."}, crop, 16, 1, "%.0f px"))
        s.crop = int(std::round(crop));

    if ((before.resolution != s.resolution || before.multiplier != s.multiplier || before.ssaa != s.ssaa ||
         before.upscale2D != s.upscale2D || before.filter != s.filter) && g_app)
        apply_display_settings(g_app);
    if (before.crt != s.crt && g_app) {
        g_app->enhancementConfig.presentation.crtStrength = s.crt;
        g_app->updateEnhancementConfig();
    }
}

void draw_about_details();
void draw_about_tab(sw::List& list) {
    list.section("YOSHI'S STORY RECOMP");
    sw::text(4, list.y, "Native Windows x64 build", sw::Secondary);
    list.y += 42;
    struct Project {
        const char* name;
        const char* url;
        const char* description;
    };
    constexpr Project projects[] = {
        {"Project", "https://github.com/damobeanrod/yoshis-story-recomp",
         "Visit the main project on GitHub for downloads, documentation and issue reports."},
        {"RT64 renderer", "https://github.com/rt64/rt64",
         "RT64 draws the game and its menus using Direct3D 12 or Vulkan on Windows."},
        {"N64ModernRuntime", "https://github.com/N64Recomp/N64ModernRuntime",
         "N64ModernRuntime provides the runtime for the recompiled game."},
    };
    list.section("PROJECTS");
    for (const auto& project : projects) {
        const float y = list.y;
        if (sw::button(project.name, "", 0, y, list.w, 58)) SDL_OpenURL(project.url);
        list.describe({project.name, project.description, "Opens GitHub in your browser."});
        sw::image(g_overlay_images.github, 15, y + 16, 26, 26);
        sw::text(55, y + 6, project.name, sw::Text, sw::Type::Label);
        sw::text(55, y + 31, project.url + sizeof("https://") - 1, sw::Muted, sw::Type::Small);
        sw::external_arrow(list.w - 28, y + 24);
        list.y += 58 + sw::row_gap(7);
    }
    if (sw::button("##about-details", "Credits & shortcuts", 0, list.y + 10, list.w, 44))
        g_about_details = true;
    list.describe({"Credits & shortcuts", "See keyboard and controller shortcuts and the people and projects behind this port."});
}

void draw_about_details() {
    heading("About");
    ImGui::TextUnformatted("Yoshi's Story Recomp");
    ImGui::TextDisabled("Native static recompilation using N64Recomp + RT64");
    ImGui::Spacing();
    ImGui::BulletText("Project: github.com/damobeanrod/yoshis-story-recomp");
    ImGui::BulletText("RT64 submodule: github.com/rt64/rt64");
    ImGui::BulletText("N64ModernRuntime: github.com/N64Recomp/N64ModernRuntime");
    ImGui::Spacing();


    heading("In-game shortcuts");
    ImGui::BulletText("F1 - hide or show the menu bar");
    ImGui::BulletText("Start + Back / Esc - open or close settings (Back tap also works)");
    ImGui::BulletText("LB / RB - previous / next settings tab");
    ImGui::BulletText("D-pad / left stick - move; A - select; B - back");
    ImGui::BulletText("Left / right - adjust a value. A opens choices or edits a slider.");
    ImGui::BulletText("F10 - cycle CRT filter (off / 0.25 / 0.5 / 1.0)");
    ImGui::BulletText("F11 or Alt+Enter - toggle fullscreen");
    ImGui::BulletText("Pause - pause or resume the game");
    ImGui::BulletText("Ctrl+M - mute or unmute");
    ImGui::Spacing();

    heading("Credits");
    ImGui::TextWrapped(
        "This recomp would not exist without the people and projects whose "
        "work it stands on. Thank you.");
    ImGui::Spacing();
    ImGui::TextDisabled("Recomp toolchain and runtime");
    ImGui::BulletText("Mr-Wiseguy - N64Recomp and the original recomp approach");
    ImGui::BulletText("N64Recomp contributors - N64ModernRuntime, librecomp, ultramodern");
    ImGui::BulletText("Zelda64Recomp / Zelda64Recompiled team - input engine, mod system lineage");
    ImGui::Spacing();
    ImGui::TextDisabled("Renderer");
    ImGui::BulletText("rt64 team - RT64 (HLE renderer, Vulkan/D3D12 backends, texture replacement)");
    ImGui::BulletText("olivieryuyu - S2DEX microcode decoding referenced by patch 0001");
    ImGui::BulletText("GLideN64 project - prior art reference for S2DEX (independent impl here)");
    ImGui::Spacing();
    ImGui::TextDisabled("UI inspiration");
    ImGui::BulletText("ThatGuyMcd - DKR-R overlay design informed this one");
    ImGui::BulletText("Omar Cornut and Dear ImGui contributors - the whole UI");
    ImGui::Spacing();
    ImGui::TextDisabled("Libraries");
    ImGui::BulletText("SDL2 - window, audio, input");
    ImGui::BulletText("plume, hlslpp, im3d, implot - vendored in RT64");
    ImGui::Spacing();
    ImGui::TextDisabled("Decompilation");
    ImGui::BulletText("decompals/yoshis-story contributors - decomp this recomp was built against");
    ImGui::Spacing();
    ImGui::TextDisabled("The game itself remains the property of Nintendo. "
                        "This recomp ships no game data; a user-supplied ROM is required.");
}

void restart_game() {
    if (!platform::restart()) {
        fprintf(stderr, "[overlay] restart failed; keeping the current game open\n");
        return;
    }
    std::_Exit(0);
}

void open_page(Page page) {
    g_page_request.store(int(page));
}

bool begin_desktop_menu(const char* label) {
    ImGui::SetNextWindowSizeConstraints(ImVec2(252 * g_menu_scale, 0), ImVec2(252 * g_menu_scale, FLT_MAX));
    const bool open = ImGui::BeginMenu(label);
    if (open) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    return open;
}

bool desktop_menu_item(const char* label, const char* shortcut = nullptr, bool checked = false) {
    // Use explicit rows: MenuItem's half-spacing expansion makes the visible
    // inset depend on font metrics and can make an auto-sized popup scroll.
    const float scale = g_menu_scale;
    ImGui::PushID(label);
    const bool pressed = ImGui::Selectable("##item", false,
        ImGuiSelectableFlags_NoPadWithHalfSpacing | ImGuiSelectableFlags_SelectOnRelease,
        ImVec2(0, 26 * scale));
    const ImVec2 start = ImGui::GetItemRectMin();
    const ImVec2 end = ImGui::GetItemRectMax();
    const float textY = start.y + (26 * scale - ImGui::GetFontSize()) / 2;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddText(ImVec2(start.x + 12 * scale, textY), ImGui::GetColorU32(ImGuiCol_Text), label);
    float right = end.x - 12 * scale;
    if (checked) {
        ImGui::RenderCheckMark(draw, ImVec2(right - 10 * scale, start.y + 8 * scale),
            ImGui::GetColorU32(ImGuiCol_Text), 10 * scale);
        right -= 20 * scale;
    }
    if (shortcut) draw->AddText(ImVec2(right - ImGui::CalcTextSize(shortcut).x, textY),
        ImGui::GetColorU32(ImGuiCol_TextDisabled), shortcut);
    ImGui::PopID();
    return pressed;
}

void desktop_menu_separator() {
    const float scale = g_menu_scale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(pos.x + 4 * scale, pos.y + 4 * scale),
        ImVec2(pos.x + width - 4 * scale, pos.y + 5 * scale),
        ImGui::GetColorU32(ImGuiCol_Separator));
    ImGui::Dummy(ImVec2(width, 9 * scale));
}

void end_desktop_menu() {
    ImGui::PopStyleVar();
    ImGui::EndMenu();
}

bool menu_bar_visible() {
    const int visibility = g_menu_visibility.load();
    return visibility >= 0 ? visibility != 0 :
        (!g_settings.fullscreen || g_visible.load() || g_menu_open.load() || game_pause::is_paused());
}

void draw_menu_bar() {
    if (!menu_bar_visible()) {
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
            ImGui::ClosePopupToLevel(0, true);
        return;
    }
    const float scale = g_menu_scale;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * scale, (24 * scale - ImGui::GetFontSize()) / 2));
    // Leave room for a 3 dp inset and a 1 dp dropdown border.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4 * scale, 4 * scale));
    // BeginMenu adds spacing on both sides of a heading.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10 * scale, 24 * scale - ImGui::GetFontSize()));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    const bool draw = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar(2);
    if (draw) {
        g_menu_height.store(ImGui::GetWindowHeight());
        ImGui::SetCursorPosX(4 * scale);
        if (begin_desktop_menu("Game")) {
            if (desktop_menu_item(game_pause::manual() ? "Resume game" : "Pause game", "Pause"))
                g_menu_action.store(Action::TogglePause);
            if (desktop_menu_item("Restart game")) g_menu_action.store(Action::Restart);
            if (desktop_menu_item("Select ROM...")) g_menu_action.store(Action::SelectRom);
            desktop_menu_separator();
            if (desktop_menu_item("Quit", "Alt+F4")) g_menu_action.store(Action::Quit);
            end_desktop_menu();
        }
        if (begin_desktop_menu("Controllers")) {
            if (desktop_menu_item("Controller mapping...")) open_page(Page::Controls);
            end_desktop_menu();
        }
        if (begin_desktop_menu("Video")) {
            if (desktop_menu_item("Video settings...")) open_page(Page::Display);
            desktop_menu_separator();
            if (desktop_menu_item("Windowed", nullptr, g_settings.window_mode() == WindowMode::Windowed))
                request_window_mode(WindowMode::Windowed);
            if (desktop_menu_item("Borderless window", nullptr, g_settings.window_mode() == WindowMode::BorderlessWindow))
                request_window_mode(WindowMode::BorderlessWindow);
            if (desktop_menu_item("Borderless fullscreen", "F11", g_settings.fullscreen))
                request_window_mode(!g_settings.fullscreen ? WindowMode::BorderlessFullscreen :
                    g_settings.borderlessWindow ? WindowMode::BorderlessWindow : WindowMode::Windowed);
            end_desktop_menu();
        }
        if (begin_desktop_menu("Audio")) {
            if (desktop_menu_item("Audio settings...")) open_page(Page::Audio);
            if (desktop_menu_item(audio_get_muted() ? "Unmute" : "Mute", "Ctrl+M")) {
                audio_set_muted(!audio_get_muted());
                settings_save(g_settings_path);
            }
            end_desktop_menu();
        }
        if (begin_desktop_menu("Tools")) {
            if (desktop_menu_item("Open data folder")) g_menu_action.store(Action::DataFolder);
            if (desktop_menu_item("Open save folder")) g_menu_action.store(Action::SaveFolder);
            end_desktop_menu();
        }
        if (begin_desktop_menu("Help")) {
            if (desktop_menu_item("About Yoshi's Story...")) open_page(Page::About);
            end_desktop_menu();
        }
        const char* hint = game_pause::is_paused() ? "Paused    |    F1  Hide menu" : "F1  Hide menu";
        const float hintX = ImGui::GetWindowWidth() - ImGui::CalcTextSize(hint).x - 20;
        if (hintX > ImGui::GetCursorPosX() + 20) {
            ImGui::SetCursorPosX(hintX);
            ImGui::TextDisabled("%s", hint);
        }
        ImGui::EndMainMenuBar();
    }
    ImGui::PopStyleVar(3);
}

bool same_settings(const YoshiSettings &a, const YoshiSettings &b) {
    if (a.resolution != b.resolution || a.multiplier != b.multiplier || a.ssaa != b.ssaa ||
        a.msaa != b.msaa || a.upscale2D != b.upscale2D || a.filter != b.filter || a.crt != b.crt ||
        a.crop != b.crop || a.fullscreen != b.fullscreen || a.borderlessWindow != b.borderlessWindow ||
        a.volume != b.volume || a.muted != b.muted || a.bindings.deadzone != b.bindings.deadzone ||
        a.bindings.invert_x != b.bindings.invert_x || a.bindings.invert_y != b.bindings.invert_y ||
        a.controller != b.controller || a.reversed_ab != b.reversed_ab)
        return false;
    for (int i = 0; i < int(N64Action::Count); i++)
        if (a.bindings.actions[i].key != b.bindings.actions[i].key ||
            a.bindings.actions[i].btn != b.bindings.actions[i].btn ||
            a.bindings.actions[i].axis != b.bindings.actions[i].axis ||
            a.bindings.actions[i].axis_direction != b.bindings.actions[i].axis_direction)
            return false;
    return true;
}

void draw_quit_confirmation(bool playstation) {
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * .5f,
                                 ImGui::GetIO().DisplaySize.y * .5f), ImGuiCond_Always, ImVec2(.5f, .5f));
    ImGui::SetNextWindowSize(sw::px(440, 216));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14 * sw::scale());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1 * sw::scale());
    if (ImGui::BeginPopupModal(kQuitPopup, nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        sw::text(24, 18, "Quit game?", sw::Text, sw::Type::Title);
        sw::paragraph(24, 66, 392, "Are you sure you want to quit to desktop?\n"
                                  "Progress since the game's last save will be lost.", sw::Secondary);
        if (ImGui::IsWindowAppearing()) sw::focus_next_control();
        if (sw::button("##cancel-quit", "Cancel", 24, 134, 180, 42) || g_cancel_quit)
            ImGui::CloseCurrentPopup();
        if (sw::button("##confirm-quit-button", "Quit game", 236, 134, 180, 42, true)) {
            ImGui::CloseCurrentPopup();
            g_menu_action.store(Action::Quit);
        }
        sw::text(24, 190, playstation ? "Cross: Select    Circle / Esc: Cancel" : "A: Select    B / Esc: Cancel",
                 sw::Muted, sw::Type::Small);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    g_cancel_quit = false;
    g_quit_confirmation = ImGui::IsPopupOpen(kQuitPopup);
}

void draw_settings_contents() {
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize, IM_COL32(4, 10, 6, 145));
    ImGui::SetNextWindowPos(g_overlay_pos);
    ImGui::SetNextWindowSize(g_overlay_size);
    ImGui::SetNextWindowScroll(ImVec2(0, 0));
    ImGui::Begin("##native-settings", nullptr, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    const float w = sw::width(), h = sw::height(), header = 108, footer = h - 64;
    const auto type = input_current_controller_type();
    const bool ps = type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 ||
                    type == SDL_CONTROLLER_TYPE_PS5;

    sw::panel(header, footer);
    sw::image(g_overlay_images.egg, 22, 11, 34, 34);
    sw::text(67, 10, "Settings", sw::Text, sw::Type::Title);
    sw::status(w - 92, 19, "Paused", true);
    if (g_save_failed)
        sw::text_right(w - 114, 19, "Could not save settings", sw::Warning);
    else if (g_pending_msaa >= 0 && g_pending_msaa != g_active_msaa)
        sw::text_right(w - 114, 19, "Restart to apply anti-aliasing", sw::Warning);
    else
        sw::text_right(w - 114, 19, g_saved ? "Changes saved" : "Changes save automatically");

    const char* pages[] = {"Video", "Audio", "Controls", "About"};
    int page = g_active;
    if (sw::button("##previous", g_gamepad_hints ? (ps ? "L1" : "LB") : "PgUp", 22, 55, 66, 38))
        page = (g_active + int(Page::Count) - 1) % int(Page::Count);
    sw::segments("##settings-tabs", 98, 53, w - 196, pages, int(Page::Count), page);
    if (sw::button("##next", g_gamepad_hints ? (ps ? "R1" : "RB") : "PgDn", w - 88, 55, 66, 38))
        page = (g_active + 1) % int(Page::Count);
    if (page != g_active) open_page(Page(page));

    const float bodyH = footer - header - 20;
    const float leftW = (w - 58) * .615f;
    const bool focus = g_focus_content.exchange(false);
    ImGui::PushID(g_active);
    if (g_about_details) {
        sw::at(22, header + 10);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, sw::px(18, 16));
        ImGui::BeginChild("##credits", sw::px(w - 44, bodyH), true);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetWindowFocus();
            ImGui::SetScrollY(0);
        }
        ImGui::PushTextWrapPos(0);
        draw_about_details();
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else {
        // Only the list scrolls. The help panel, tab strip and actions stay put.
        sw::at(18, header + 10);
        if (focus) ImGui::SetNextWindowScroll(ImVec2(0, 0));
        ImGui::BeginChild("##rows", sw::px(leftW, bodyH), false,
                          ImGuiWindowFlags_NavFlattened | ImGuiWindowFlags_NoBackground);
        // Full-width rows start at the left clip edge. Leave room in the
        // existing gutter for ImGui's 4 px focus outline and anti-aliasing.
        // Otherwise ImGui clips all four sides to the outline's own bounds.
        const auto* draw = ImGui::GetWindowDrawList();
        auto clipMin = draw->GetClipRectMin();
        clipMin.x -= sw::FocusMarginPixels;
        ImGui::PushClipRect(clipMin, draw->GetClipRectMax(), false);
        if (focus) sw::focus_next_control();
        const float stride = std::clamp((bodyH - 85) / 8, 43.f, 54.f);
        sw::List list{g_help, leftW - 17, stride, 4};
        switch (Page(g_active)) {
        case Page::Display:  draw_display_tab(list); break;
        case Page::Audio:    draw_audio_tab(list); break;
        case Page::Controls: draw_controls_tab(list); break;
        case Page::About:    draw_about_tab(list); break;
        default: break;
        }
        ImGui::PopClipRect();
        ImGui::EndChild();

        const float rightX = 18 + leftW + 16, rightW = w - rightX - 22;
        const bool controls = Page(g_active) == Page::Controls;
        if (controls) {
            const char* device = input_current_controller_name();
            const float y = header + 24;
            if (device)
                sw::image(ps ? g_overlay_images.playstation : g_overlay_images.xbox, rightX, y, 70, 52);
            else
                sw::gamepad(rightX + 9, y, 48);
            sw::status(rightX + 84, y, device ? "Connected" : "No controller", device != nullptr);
            sw::paragraph(rightX + 84, y + 22, rightW - 88, device ? device : "Keyboard available", sw::Text);
        }
        const float inset = controls ? 100.f : 0.f;
        sw::details(rightX, header + 10 + inset, rightW, bodyH - inset, g_help, Page(g_active) == Page::Audio);
    }
    ImGui::PopID();

    const bool capturing = g_capture_target != CaptureTarget::None;
    const char* hint = capturing ? "Press a new input     Back / Esc  Cancel" :
        g_gamepad_hints ? (ps ? "D-pad  Move / adjust     Cross  Select     Circle  Back" :
                                "D-pad  Move / adjust     A  Select     B  Back") :
                          "Arrows  Move / adjust     Enter  Select     Esc  Back";
    sw::text(22, footer + 22, hint, capturing ? sw::Warning : sw::Secondary, sw::Type::Small);
    if (g_about_details && sw::button("##overview", "Back to About", w - 448, footer + 11, 140, 42)) {
        g_about_details = false;
        g_focus_content.store(true);
    }
    if (sw::button("##quit", "Quit", w - 298, footer + 11, 96, 42)) {
        g_capture_target = CaptureTarget::None;
        ImGui::GetIO().ClearInputKeys();
        ImGui::OpenPopup(kQuitPopup);
        g_quit_confirmation = true;
    }
    if (sw::button("##done", "Return to game", w - 192, footer + 11, 170, 42, true))
        g_close_requested.store(true);
    draw_quit_confirmation(ps);
    ImGui::End();
}

void save_settings_changes() {
    const auto now = SDL_GetTicks64();
    auto values = g_settings;
    if (g_pending_msaa >= 0) values.msaa = g_pending_msaa;
    if (!same_settings(values, g_saved_settings)) {
        g_saved = false;
        if ((!ImGui::IsAnyItemActive() && !g_save_failed) || now - g_last_settings_save >= 500) {
            g_last_settings_save = now;
            g_save_failed = !settings_save(g_settings_path, &values);
            if (!g_save_failed) {
                g_saved_settings = values;
                g_saved = true;
            }
        }
    }
}

void initialize_game_ui() {
    g_menu_scale = platform::window_scale(g_sdl_window);
    // Preserve every DPI preset without rounding the texture up to the
    // next power of two. Both RT64 backends upload the actual RGBA extent.
    ImGui::GetIO().Fonts->Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    g_menu_fonts.load(13);
    // Bake once at high density and scale down to fit the game viewport. This
    // avoids rebuilding an atlas that the RT64 present thread is still using.
    g_overlay_fonts.load(2.0f);
    g_overlay_images.load(ImGui::GetIO().Fonts, 2.0f);
    ImGui::GetIO().FontDefault = g_menu_fonts.at(g_menu_scale);
}

void prepare_game_ui() {
    g_menu_scale = platform::window_scale(g_sdl_window);
    if (g_visible.load()) {
        int w, h;
        SDL_GetWindowSize(g_sdl_window, &w, &h);
        const float margin = std::min(24.0f * g_menu_scale, std::min(w, h) * .025f);
        const float availableW = std::max(1.f, w - 2 * margin);
        const float availableH = std::max(1.f, h - 2 * margin);
        // Keep controls readable on large displays and fit the entire shell in
        // smaller windows. A wide monitor never stretches the two columns apart.
        const float preferred = std::max(g_menu_scale, std::min(w / 1280.f, h / 864.f));
        const float scale = std::max(.1f, std::min({preferred, availableW / 940, availableH / 630}));
        g_overlay_size = ImVec2(std::min(1000 * scale, availableW), std::min(706 * scale, availableH));
        g_overlay_pos = ImVec2((w - g_overlay_size.x) / 2, (h - g_overlay_size.y) / 2);
        sw::begin_frame(scale, g_overlay_fonts);
    } else {
        ImGui::GetIO().FontGlobalScale = 1.0f;
        ui::apply_style(g_menu_scale);
        ImGui::GetIO().FontDefault = g_menu_fonts.at(g_menu_scale);
    }
}

void draw_game_ui() {
    if (g_visible.load()) {
        draw_settings_contents();
        save_settings_changes();
        g_menu_open.store(false);
    } else {
        draw_menu_bar();
        g_menu_open.store(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    }
}

void close_settings_overlay() {
    std::scoped_lock lock(g_app->presentQueue->inspectorMutex);
    ScopedContext context(g_game_context);
    if (g_pending_msaa >= 0) g_settings.msaa = g_pending_msaa;
    settings_save(g_settings_path);
    ImGui::ClosePopupsOverWindow(nullptr, false);
    ImGui::ClearActiveID();
    ImGui::GetIO().ClearInputKeys();
    g_capture_target = CaptureTarget::None;
    g_quit_confirmation = g_cancel_quit = false;
    g_visible.store(false);
}

void show_settings_overlay(int page) {
    std::scoped_lock lock(g_app->presentQueue->inspectorMutex);
    ScopedContext context(g_game_context);
    if (!g_visible.load()) {
        g_saved = g_save_failed = false;
        g_saved_settings = g_settings;
        if (g_pending_msaa >= 0) g_saved_settings.msaa = g_pending_msaa;
        g_last_settings_save = 0;
        ImGui::GetIO().ClearInputKeys();
    }
    ImGui::ClosePopupsOverWindow(nullptr, false);
    ImGui::ClearActiveID();
    g_menu_open.store(false);
    g_active = page;
    g_help = {};
    g_capture_target = CaptureTarget::None;
    g_about_details = false;
    g_quit_confirmation = g_cancel_quit = false;
    g_visible.store(true);
    g_focus_content.store(true);
}

} // namespace

static std::atomic<int> g_window_mode_request{-1};

void request_window_mode(WindowMode mode) {
    g_window_mode_request.store(int(mode), std::memory_order_release);
}

namespace overlay {

void attach(RT64::Application& app) {
    std::scoped_lock guard(g_attach_mutex);
    if (g_app) return;
    if (app.presentQueue == nullptr || app.device == nullptr ||
        app.swapChain == nullptr || app.appWindow == nullptr) {
        return;
    }
    std::scoped_lock lock(app.presentQueue->inspectorMutex);
    app.presentQueue->inspector = std::make_unique<RT64::Inspector>(
        app.device.get(), app.swapChain.get(), app.chosenGraphicsAPI,
        app.appWindow->sdlWindow);
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard
                    | ImGuiConfigFlags_NavEnableGamepad;
    // RT64's SDL2 ImGui backend strips controller handling, so we feed the
    // gamepad into ImGui ourselves (see feed_controller_to_imgui). Marking
    // HasGamepad is required for Nav to pick up those input events.
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    g_game_context = ImGui::GetCurrentContext();
    initialize_game_ui();

    g_app = &app;
    g_pending_msaa = -1;
    g_active_msaa = g_settings.msaa;
}

void detach(RT64::Application& app) {
    std::scoped_lock guard(g_attach_mutex);
    if (g_visible.load(std::memory_order_acquire)) {
        // Persist any pending edits on the way out.
        if (g_pending_msaa >= 0) g_settings.msaa = g_pending_msaa;
        settings_save(g_settings_path);
    }
    g_visible.store(false, std::memory_order_release);
    if (app.presentQueue != nullptr) {
        std::scoped_lock lock(app.presentQueue->inspectorMutex);
        app.presentQueue->inspector.reset();
    }
    g_app = nullptr;
    g_game_context = nullptr;
}

// The SDL thread holds g_attach_mutex while using the application.
static void draw_game_frame(RT64::Application& app) {
    if (app.presentQueue == nullptr || app.framebufferGraphicsWorker == nullptr) return;
    std::scoped_lock lock(app.presentQueue->inspectorMutex);
    RT64::Inspector* inspector = app.presentQueue->inspector.get();
    if (inspector == nullptr) return;

    ScopedContext context(g_game_context);
    prepare_game_ui();
    inspector->newFrame(app.framebufferGraphicsWorker.get());
    draw_game_ui();
    inspector->endFrame();
}

void process_actions() {
    // Never block the Win32 event pump on the renderer while it is creating
    // or destroying the inspector. Keep the application alive for this frame.
    std::unique_lock guard(g_attach_mutex, std::try_to_lock);
    if (!guard || !g_app || !g_app->presentQueue) return;

    const int modeRequest = g_window_mode_request.exchange(-1, std::memory_order_acq_rel);
    if (modeRequest >= 0) {
        const auto mode = WindowMode(modeRequest);
        const bool fullscreen = mode == WindowMode::BorderlessFullscreen;
        if (SDL_SetWindowFullscreen(g_sdl_window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) != 0)
            fprintf(stderr, "[display] Fullscreen change failed: %s\n", SDL_GetError());
        g_settings.fullscreen = (SDL_GetWindowFlags(g_sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
        if (!g_settings.fullscreen) {
            if (!fullscreen) g_settings.borderlessWindow = mode == WindowMode::BorderlessWindow;
            SDL_SetWindowBordered(g_sdl_window, g_settings.borderlessWindow ? SDL_FALSE : SDL_TRUE);
        }
        platform::apply_window_chrome(g_sdl_window);
        settings_save(g_settings_path);
        fprintf(stderr, "[display] Window mode: %s\n", g_settings.fullscreen ? "borderless fullscreen" :
            g_settings.borderlessWindow ? "borderless window" : "windowed");
    }
    const Action action = g_menu_action.exchange(Action::None);
    if (action == Action::Restart || action == Action::Quit) {
        if (g_pending_msaa >= 0) g_settings.msaa = g_pending_msaa;
        if (g_visible.load() || action == Action::Restart) settings_save(g_settings_path);
        if (action == Action::Restart) restart_game();
        else std::_Exit(0);
    } else if (action == Action::TogglePause) {
        game_pause::toggle_manual();
    } else if (action == Action::SelectRom) {
        const bool paused = game_pause::is_paused();
        game_pause::set_paused(true);
        audio_set_paused(true);
        // Native dialogs run on SDL's main thread, outside the renderer lock.
        ensure_rom(g_settings_path.parent_path(), g_sdl_window, true);
        // Every accepted ROM has the same verified contents.
        game_pause::set_paused(paused);
        audio_set_paused(paused);
    } else if (action == Action::DataFolder || action == Action::SaveFolder) {
        auto folder = g_settings_path.parent_path();
        if (action == Action::SaveFolder) folder /= "saves";
        if (!platform::open_folder(folder)) fprintf(stderr, "[menu] Could not open folder\n");
    }
    if (g_close_requested.exchange(false)) {
        g_page_request.store(-1);
        close_settings_overlay();
    }
    const int page = g_page_request.exchange(-1);
    if (page >= 0) show_settings_overlay(page);
    const bool paused = game_pause::manual() || is_visible();
    if (paused != game_pause::is_paused()) {
        game_pause::set_paused(paused);
        audio_set_paused(paused);
        fprintf(stderr, "[game] %s\n", paused ? "Paused" : "Resumed");
    }
    // SDL events, settings edits, controller selection and UI frame creation
    // stay together on the main thread. RT64 consumes the completed draw data
    // under the inspector lock on its present thread.
    const auto now = SDL_GetTicks64();
    if (now - g_game_last_frame >= 16) {
        g_game_last_frame = now;
        draw_game_frame(*g_app);
    }
}

void cycle_page(int delta) {
    open_page(Page((g_active + delta + int(Page::Count)) % int(Page::Count)));
}

// Let ImGui cancel an open combo or finish editing a slider first. Only a
// second Back at the page level returns to the game.
bool settings_back() {
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) ||
        ImGui::IsAnyItemActive()) return false;
    if (g_about_details) {
        g_about_details = false;
        g_focus_content.store(true);
    } else {
        g_close_requested.store(true);
    }
    return true;
}

// Called with the inspector lock held. Keeping routing separate also lets the
// ROM-free UI test exercise real SDL controller events and the menu bar.
static bool route_event(SDL_Event* event) {
    // Close the main window through the same path as Quit, so edits still
    // waiting for the deferred settings write are saved before exiting.
    if (event->type == SDL_QUIT ||
        (event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_CLOSE &&
         event->window.windowID == SDL_GetWindowID(g_sdl_window))) {
        g_menu_action.store(Action::Quit);
        return true;
    }
    ScopedContext context(g_game_context);
    const auto currentId = input_current_controller_id();
    auto* current = SDL_GameControllerFromInstanceID(currentId);
    // SDL can queue synthetic button-up events before DEVICE_REMOVED. Do not
    // mistake a disconnected controller's Back release for a settings shortcut.
    const auto selected = current && SDL_GameControllerGetAttached(current) ? currentId : -1;
    if (g_navigation_controller != selected) {
        g_navigation_controller = selected;
        g_settings_shortcut.reset();
        g_navigation_state = {};
        g_shortcut_blocks_input.store(false);
        // A removed/replaced device may never send its button-up or neutral
        // axis events. Drop any remaining navigation keys.
        for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadRStickDown; ++key)
            ImGui::GetIO().AddKeyEvent(ImGuiKey(key), false);
        g_gamepad_hints = false;
        g_capture_target = CaptureTarget::None;
    }
    // Only the selected device may navigate or rebind the settings overlay.
    if ((event->type == SDL_CONTROLLERBUTTONDOWN || event->type == SDL_CONTROLLERBUTTONUP) &&
        event->cbutton.which != selected) return true;
    if (event->type == SDL_CONTROLLERAXISMOTION && event->caxis.which != selected) return true;
    if ((event->type == SDL_CONTROLLERBUTTONDOWN || event->type == SDL_CONTROLLERBUTTONUP) &&
        event->cbutton.button < input::button_count)
        g_navigation_state.buttons[event->cbutton.button] = event->type == SDL_CONTROLLERBUTTONDOWN;
    if (event->type == SDL_CONTROLLERAXISMOTION && event->caxis.axis < input::axis_count)
        g_navigation_state.axes[event->caxis.axis] = event->caxis.value / 32767.f;
    if (event->type == SDL_CONTROLLERBUTTONDOWN ||
        (event->type == SDL_CONTROLLERAXISMOTION && event->caxis.axis <= SDL_CONTROLLER_AXIS_LEFTY &&
         std::abs(int(event->caxis.value)) > 9830))
        g_gamepad_hints = true;
    if (event->type == SDL_KEYDOWN || event->type == SDL_MOUSEBUTTONDOWN)
        g_gamepad_hints = false;
    if ((event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_FOCUS_LOST) ||
        event->type == SDL_CONTROLLERDEVICEREMOVED)
        g_capture_target = CaptureTarget::None;

    if ((event->type == SDL_CONTROLLERBUTTONDOWN || event->type == SDL_CONTROLLERBUTTONUP) &&
        (event->cbutton.button == SDL_CONTROLLER_BUTTON_START || event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK)) {
        const bool capture = g_capture_target != CaptureTarget::None;
        const bool shortcut = g_settings_shortcut.button(event->cbutton.button == SDL_CONTROLLER_BUTTON_START,
            event->type == SDL_CONTROLLERBUTTONDOWN, !capture);
        g_shortcut_blocks_input.store(g_settings_shortcut.blocks_gameplay());
        if (shortcut) {
            if (g_quit_confirmation) g_cancel_quit = true;
            else toggle();
            return true;
        }
        if (!capture && (event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK ||
                         g_settings_shortcut.blocks_gameplay())) return true;
    }

    const bool capture = g_visible.load() || g_page_request.load() >= 0 || g_menu_open.load();
    const int menuButton = capture || g_quit_confirmation ? menu_button(*event) : SDL_CONTROLLER_BUTTON_INVALID;
    if (g_quit_confirmation &&
        ((event->type == SDL_CONTROLLERBUTTONDOWN && menuButton == SDL_CONTROLLER_BUTTON_B) ||
         (event->type == SDL_KEYDOWN && !event->key.repeat && event->key.keysym.scancode == SDL_SCANCODE_ESCAPE))) {
        g_cancel_quit = true;
        return true;
    }

    // Let the shared loop handle fullscreen even when settings have focus.
    if (event->type == SDL_KEYDOWN && !event->key.repeat &&
        (event->key.keysym.scancode == SDL_SCANCODE_F11 ||
         ((event->key.keysym.scancode == SDL_SCANCODE_RETURN || event->key.keysym.scancode == SDL_SCANCODE_KP_ENTER) &&
          (event->key.keysym.mod & KMOD_ALT)))) return false;

    if (event->type == SDL_KEYDOWN && !event->key.repeat && event->key.keysym.scancode == SDL_SCANCODE_F1) {
        g_menu_visibility.store(menu_bar_visible() ? 0 : 1);
        return true;
    }

    // Capture the next key or button before handling navigation shortcuts.
    // Esc cancels a pending binding and keeps the settings open.
    if (g_capture_target != CaptureTarget::None) {
        if (event->type == SDL_KEYDOWN && !event->key.repeat) {
            const SDL_Scancode sc = event->key.keysym.scancode;
            if (sc == SDL_SCANCODE_ESCAPE) {
                // Esc cancels without assigning
                g_capture_target = CaptureTarget::None;
                return true;
            }
            if (g_capture_target == CaptureTarget::Keyboard && g_capture_action_idx >= 0) {
                g_settings.bindings.actions[g_capture_action_idx].key = sc;
                g_capture_target = CaptureTarget::None;
            }
            return true;
        }
        if (event->type == SDL_CONTROLLERBUTTONDOWN) {
            const int btn = event->cbutton.button;
            // Back cancels capture. Shoulder buttons remain valid bindings.
            const bool reserved = btn == SDL_CONTROLLER_BUTTON_BACK;
            if (!reserved && g_capture_target == CaptureTarget::Controller &&
                g_capture_action_idx >= 0) {
                if (event->cbutton.which != input_current_controller_id()) return true;
                g_settings.bindings.actions[g_capture_action_idx].bind_button(btn);
            }
            g_capture_target = CaptureTarget::None;
            return true;
        }
        if (event->type == SDL_CONTROLLERAXISMOTION && g_capture_target == CaptureTarget::Controller &&
            g_capture_action_idx >= 0 && event->caxis.which == input_current_controller_id()) {
            if (g_axis_capture.motion(event->caxis.axis, event->caxis.value / 32767.f,
                                      g_settings.bindings.actions[g_capture_action_idx]))
                g_capture_target = CaptureTarget::None;
            return true;
        }
        // Keep mouse/focus events flowing so a different binding, Reset or Done
        // can cancel capture, and ImGui does not retain stale pointer state.
        if (event->type != SDL_MOUSEMOTION && event->type != SDL_MOUSEBUTTONDOWN &&
            event->type != SDL_MOUSEBUTTONUP && event->type != SDL_MOUSEWHEEL && event->type != SDL_WINDOWEVENT)
            return true;
    }

    // Escape and the controller's B button go back one UI level.
    if (event->type == SDL_KEYDOWN && !event->key.repeat) {
        const SDL_Scancode code = event->key.keysym.scancode;
        // The shared SDL loop owns the gameplay shortcuts.
        if (code == SDL_SCANCODE_PAUSE && !g_visible.load()) return false;
        if (code == SDL_SCANCODE_M && (event->key.keysym.mod & KMOD_CTRL)) return false;
        if (code == SDL_SCANCODE_ESCAPE) {
            if (!g_visible.load()) { toggle(); return true; }
            if (settings_back()) return true;
        }
        if (g_visible.load() && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            if (code == SDL_SCANCODE_PAGEUP) { cycle_page(-1); return true; }
            if (code == SDL_SCANCODE_PAGEDOWN) { cycle_page(1); return true; }
        }
    }

    if (g_visible.load() && event->type == SDL_CONTROLLERBUTTONDOWN) {
        const bool editing = ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        switch (menuButton) {
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: if (!editing) { cycle_page(-1); return true; } break;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: if (!editing) { cycle_page(1); return true; } break;
            case SDL_CONTROLLER_BUTTON_B: if (settings_back()) return true; break;
            default: break;
        }
    }
    // Feed pointer movement even while settings are closed, so the persistent
    // top menu remains clickable. Inspector access is serialized with drawing.
    ImGui_ImplSDL2_ProcessEvent(event);
    if (capture) feed_controller_to_imgui(*event, menuButton);
    if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP)
        return capture || (menu_bar_visible() && event->button.y < g_menu_height.load());
    if (event->type == SDL_MOUSEMOTION)
        return capture || (menu_bar_visible() && event->motion.y < g_menu_height.load());
    if (event->type == SDL_WINDOWEVENT) return false;
    return capture;
}

bool handle_event(SDL_Event* event) {
    std::unique_lock guard(g_attach_mutex, std::try_to_lock);
    if (!guard || !event || !g_app || !g_app->presentQueue) return false;
    std::scoped_lock lock(g_app->presentQueue->inspectorMutex);
    auto* inspector = g_app->presentQueue->inspector.get();
    if (!inspector) return false;
    return route_event(event);
}

void toggle() {
    if (g_visible.load() || g_page_request.load() >= 0) g_close_requested.store(true);
    else open_page(Page(g_active));
}

bool is_visible() {
    return g_visible.load() || g_page_request.load() >= 0 || g_menu_open.load() ||
        g_shortcut_blocks_input.load();
}

} // namespace overlay
