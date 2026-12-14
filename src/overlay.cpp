// In-game settings and menu bar.
//
// Pattern copied from ThatGuyMcd/DKR-R runtime_ui.cpp attach/detach/draw: we
// construct our own RT64::Inspector, install it in app.presentQueue->inspector,
// and drive its newFrame/endFrame ourselves. RT64 only drives the Inspector
// itself when userConfig->developerMode is true (rt64_state.cpp:1653), which
// we keep off, so we have exclusive ownership of its ImGui frame.

#include "overlay.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cfloat>
#include <mutex>

#include <unistd.h>   // execvp for the Restart button

#include <SDL.h>
#include "imgui.h"
// PushItemFlag keeps the shoulder-controlled tabs out of the D-pad focus order.
#include "imgui_internal.h"

#include "hle/rt64_application.h"
#include "hle/rt64_application_window.h"
#include "hle/rt64_present_queue.h"
#include "gui/rt64_inspector.h"

#include "launcher.h"
#include "menu_buttons.h"
#include "settings_shortcut.h"

// Keep the menu usable in builds without the pause or ROM picker modules.
#if __has_include("game_pause.h")
#include "game_pause.h"
#define YOSHI_HAVE_GAME_PAUSE
#endif
#if __has_include("rom_setup.h")
#include "rom_setup.h"
#define YOSHI_HAVE_ROM_PICKER
#endif

// Defined in main.cpp; argv[0] of the process so we can execvp ourselves on
// Restart. Nullable before main() runs.
extern char* yoshi_argv0;

namespace {

std::atomic<bool> g_visible{false};
std::mutex g_attach_mutex;
bool g_attached = false;
RT64::Application* g_app = nullptr;   // only valid while g_attached is true
ImFont* g_overlay_font = nullptr;     // bigger font added to the atlas on attach

// DKR-R-style capture state for button rebinding in the Controls tab.
// When CaptureTarget != None, handle_event() intercepts the next key/button.
enum class CaptureTarget { None, Keyboard, Controller };
CaptureTarget g_capture_target = CaptureTarget::None;
int g_capture_action_idx = -1;
input::AxisCapture g_axis_capture;
SDL_JoystickID g_navigation_controller = -1;
// Window size the user last resized the overlay to, in pixels. 0 = use default.
// Persists for the life of the process; reset at each attach().
ImVec2 g_overlay_size{0, 0};

enum class Page { Video, Audio, Controls, About, Count };
enum class Action { None, Restart, Quit, SelectRom, DataFolder, SaveFolder };
std::atomic<Action> g_action{Action::None};
std::atomic<bool> g_menu_open{false};
int g_menu_visibility = -1; // Automatic until F1 explicitly shows or hides it.
int g_initial_msaa = 0;
Page g_page = Page::Video;
bool g_focus_content = false;
bool g_save_failed = false;
bool g_confirm_quit = false;
bool g_cancel_quit = false;
input::SettingsShortcut g_shortcut;
SDL_JoystickID g_shortcut_device = -1;
std::atomic<bool> g_shortcut_blocks_input{false};

void reset_shortcut(SDL_JoystickID device = -1) {
    g_shortcut.reset();
    g_shortcut_blocks_input = false;
    g_shortcut_device = device;
}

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
            case SDL_CONTROLLER_BUTTON_DPAD_UP:        key = ImGuiKey_GamepadDpadUp; break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:      key = ImGuiKey_GamepadDpadDown; break;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:      key = ImGuiKey_GamepadDpadLeft; break;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:     key = ImGuiKey_GamepadDpadRight; break;
            case SDL_CONTROLLER_BUTTON_A:              key = ImGuiKey_GamepadFaceDown; break;
            case SDL_CONTROLLER_BUTTON_B:              key = ImGuiKey_GamepadFaceRight; break;
            case SDL_CONTROLLER_BUTTON_X:              key = ImGuiKey_GamepadFaceLeft; break;
            case SDL_CONTROLLER_BUTTON_Y:              key = ImGuiKey_GamepadFaceUp; break;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:   key = ImGuiKey_GamepadL1; break;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:  key = ImGuiKey_GamepadR1; break;
            default: break;
        }
        if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
    } else if (e.type == SDL_CONTROLLERAXISMOTION) {
        const float v = e.caxis.value / 32767.0f;
        if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            io.AddKeyEvent(ImGuiKey_GamepadLStickLeft,  v < -0.3f);
            io.AddKeyEvent(ImGuiKey_GamepadLStickRight, v > 0.3f);
        } else if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            io.AddKeyEvent(ImGuiKey_GamepadLStickUp,    v < -0.3f);
            io.AddKeyEvent(ImGuiKey_GamepadLStickDown,  v > 0.3f);
        }
    }
}

void help_tip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void heading(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.56f, 0.93f, 0.62f, 1.0f));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Spacing();
}

// Labels sit above the corresponding full-width controls.
void field_label(const char* text) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.93f, 0.84f, 1.0f));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void field_desc(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.80f, 0.90f, 1.0f));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// Human-readable name for an SDL_GameControllerButton value.
// Mirrors DKR-R runtime_controls_ui.inl FriendlyBinding.
static const char* button_name(int btn) {
    switch (btn) {
        case SDL_CONTROLLER_BUTTON_A:             return "A";
        case SDL_CONTROLLER_BUTTON_B:             return "B";
        case SDL_CONTROLLER_BUTTON_X:             return "X";
        case SDL_CONTROLLER_BUTTON_Y:             return "Y";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return "LB";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB";
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return "L-stick";
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return "R-stick";
        case SDL_CONTROLLER_BUTTON_DPAD_UP:       return "D-pad \xe2\x86\x91";
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return "D-pad \xe2\x86\x93";
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return "D-pad \xe2\x86\x90";
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return "D-pad \xe2\x86\x92";
        case SDL_CONTROLLER_BUTTON_START:         return "Start";
        case SDL_CONTROLLER_BUTTON_BACK:          return "Back";
        case SDL_CONTROLLER_BUTTON_GUIDE:         return "Guide";
        default: {
            const auto* name = SDL_GameControllerGetStringForButton(SDL_GameControllerButton(btn));
            return name ? name : "?";
        }
    }
}

const char* controller_binding_name(const N64Binding& binding, bool reversed) {
    if (binding.btn >= 0) return button_name(overlay::button_label(binding.btn, reversed));
    const bool negative = binding.axis_direction < 0;
    switch (binding.axis) {
        case SDL_CONTROLLER_AXIS_LEFTX:        return negative ? "L-stick left" : "L-stick right";
        case SDL_CONTROLLER_AXIS_LEFTY:        return negative ? "L-stick up" : "L-stick down";
        case SDL_CONTROLLER_AXIS_RIGHTX:       return negative ? "R-stick left" : "R-stick right";
        case SDL_CONTROLLER_AXIS_RIGHTY:       return negative ? "R-stick up" : "R-stick down";
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT:  return "L-trigger";
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: return "R-trigger";
        default: return "Unbound";
    }
}

void draw_controls_tab() {
    heading("CONTROLS");
    ImGui::PushItemWidth(-1.0f);

    // --- Device ---
    field_label("CONTROLLER");
    const auto devices = input_controllers();
    const auto active = input_current_controller_id();
    const bool automatic = g_settings.controller.empty();
    std::string preview = automatic ? "Automatic" : "Waiting for selected device";
    for (const auto& device : devices) {
        if (device.id == active) preview = automatic ? "Automatic - " + device.label : device.label;
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * 15, 0), ImVec2(FLT_MAX, FLT_MAX));
    if (ImGui::BeginCombo("##device", preview.c_str())) {
        if (ImGui::Selectable("Automatic", automatic)) {
            input_select_controller({});
            settings_save(g_settings_path);
        }
        for (const auto& device : devices) {
            ImGui::PushID(device.id);
            if (ImGui::Selectable(device.label.c_str(), g_settings.controller == device.key)) {
                input_select_controller(device.key);
                settings_save(g_settings_path);
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (active < 0) ImGui::TextDisabled("Keyboard available");
    const auto device_key = overlay::device_key(devices, active);
    bool reversed = g_settings.reversed_ab.contains(device_key);
    ImGui::BeginDisabled(device_key.empty());
    if (ImGui::Checkbox("Reverse A/B", &reversed)) {
        overlay::set_reverse_ab(device_key, reversed);
        settings_save(g_settings_path);
    }
    ImGui::EndDisabled();
    field_desc("If B selects and A goes back, swap the labels and menu controls for this controller. "
               "Gameplay bindings stay the same.");
    ImGui::Spacing();

    // --- Stick ---
    field_label("DEADZONE");
    ImGui::SliderFloat("##dz", &g_settings.bindings.deadzone, 0.0f, 0.5f, "%.2f");
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_save(g_settings_path);
    field_desc("Minimum stick deflection registered as movement. Default: 0.15.");

    field_label("STICK AXIS");
    if (ImGui::Checkbox("Invert horizontal (X)", &g_settings.bindings.invert_x)) settings_save(g_settings_path);
    ImGui::SameLine();
    if (ImGui::Checkbox("Invert vertical (Y)", &g_settings.bindings.invert_y)) settings_save(g_settings_path);
    ImGui::Spacing();

    // --- Button mapping table ---
    heading("BUTTON MAPPING");
    field_desc("Choose a cell, then press a key, button or trigger, or move a stick. "
               "Release held axes first. Esc or Back cancels.");
    ImGui::Spacing();

    static const char* const kActionLabels[] = {
        "A", "B", "Z", "Start",
        "L (shoulder)", "R (shoulder)",
        "C Up", "C Down", "C Left", "C Right",
        "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right",
        "Stick Up", "Stick Down", "Stick Left", "Stick Right",
    };
    static_assert(sizeof(kActionLabels) / sizeof(kActionLabels[0]) ==
                  static_cast<int>(N64Action::Count), "label count mismatch");

    if (ImGui::BeginTable("##bindings", 3,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn("N64 BUTTON", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("KEYBOARD",   ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("CONTROLLER", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < int(N64Action::Count); i++) {
            ImGui::TableNextRow();
            const float btnW = -FLT_MIN; // Fill each cell, not the whole table.

            // Col 0: action name
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(kActionLabels[i]);

            // Col 1: keyboard binding
            ImGui::TableSetColumnIndex(1);
            {
                const int sc = g_settings.bindings.actions[i].key;
                char label[80];
                const bool capturing = g_capture_target == CaptureTarget::Keyboard &&
                                       g_capture_action_idx == i;
                if (capturing) {
                    snprintf(label, sizeof(label), "Press a key...###kb%d", i);
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.18f, 0.12f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.90f, 0.25f, 0.18f, 1.0f));
                } else if (sc < 0) {
                    snprintf(label, sizeof(label), "Unbound###kb%d", i);
                } else {
                    snprintf(label, sizeof(label), "%s###kb%d",
                             SDL_GetScancodeName(static_cast<SDL_Scancode>(sc)), i);
                }
                if (ImGui::Button(label, ImVec2(btnW, 0))) {
                    g_capture_action_idx = i;
                    g_capture_target = CaptureTarget::Keyboard;
                    overlay::release_menu_buttons();
                }
                if (capturing) ImGui::PopStyleColor(2);
            }

            // Col 2: controller binding
            ImGui::TableSetColumnIndex(2);
            {
                const bool capturing = g_capture_target == CaptureTarget::Controller &&
                                       g_capture_action_idx == i;
                const auto& binding = g_settings.bindings.actions[i];
                char label[80];
                snprintf(label, sizeof(label), "%s###ct%d",
                         capturing ? "Listening..." : controller_binding_name(binding, reversed), i);
                ImGui::BeginDisabled(active < 0);
                if (ImGui::Button(label, ImVec2(btnW, 0))) {
                    g_capture_action_idx = i;
                    g_capture_target = CaptureTarget::Controller;
                    g_axis_capture.begin(input_current_controller_state());
                    overlay::release_menu_buttons();
                }
                ImGui::EndDisabled();
            }
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    if (ImGui::Button("Reset to defaults")) {
        input_bindings_reset_defaults(g_settings.bindings);
        settings_save(g_settings_path);
        g_capture_target = CaptureTarget::None;
    }
    help_tip("Restore all keyboard and controller bindings to their factory defaults.");

    ImGui::PopItemWidth();
}

void draw_audio_tab() {
    heading("AUDIO");
    ImGui::PushItemWidth(-1.0f);

    // Work in 0..100 so SliderFloat can use "%.0f%%" as a live printf format.
    // ImGui substitutes the current float value into the format string each
    // frame — passing a pre-formatted string like "75%" freezes the display.
    float volPct = audio_get_volume() * 100.0f;
    bool muted   = audio_get_muted();

    field_label("MASTER VOLUME");
    const float muteW  = ImGui::GetFontSize() * 4.5f;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - muteW - spacing);
    if (ImGui::SliderFloat("##vol", &volPct, 0.0f, 100.0f,
                           muted ? "Muted" : "%.0f%%")) {
        audio_set_volume(volPct / 100.0f);
        if (muted) { audio_set_muted(false); muted = false; }
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_save(g_settings_path);
    ImGui::SameLine();
    if (ImGui::Button(muted ? "Unmute" : "Mute", ImVec2(muteW, 0))) {
        audio_set_muted(!muted);
        settings_save(g_settings_path);
    }

    ImGui::Spacing();
    field_desc("Ctrl+M toggles mute during play. Pause freezes the game and audio.");
    field_label("ABOUT AUDIO");
    field_desc("Yoshi's Story mixes music, effects and voice together inside "
               "the N64 audio microcode (aspMain) before the samples reach us. "
               "There is no separate per-channel split to expose, so Master "
               "Volume is the only control available.");

    ImGui::PopItemWidth();
}

void draw_display_tab() {
    heading("VIDEO");
    YoshiSettings& s = g_settings;
    YoshiSettings before = s;

    ImGui::PushItemWidth(-1.0f);   // full-width widgets like the DKR-R ref

    static const char* const resNames[] = {
        "Native (320x240)", "Fit window", "2x (640x480)", "3x (960x720)",
        "4x (1280x960)", "5x (1600x1200)", "6x (1920x1440)", "8x (2560x1920)",
        "10x (3200x2400)" };
    int resIndex = resolution_index(s);
    field_label("INTERNAL RESOLUTION");
    if (ImGui::Combo("##resolution", &resIndex, resNames, IM_ARRAYSIZE(resNames))) {
        set_resolution_index(s, resIndex);
        // Native has no internal buffer to supersample; reset SSAA to Off.
        if (s.resolution == YoshiSettings::Native) s.ssaa = 1;
    }
    field_desc("Native is the console's own 320x240. Fit window picks the largest "
               "whole multiple of 240 lines. 2x-8x is a fixed size and enables supersampling.");

    const bool manual = s.resolution == YoshiSettings::Manual;
    static const char* const ssaaNames[] = { "Off", "2x", "3x", "4x", "5x" };
    int ssaaIndex = std::clamp(s.ssaa, 1, 5) - 1;
    field_label("SUPERSAMPLING");
    ImGui::BeginDisabled(!manual);
    if (ImGui::Combo("##ssaa", &ssaaIndex, ssaaNames, IM_ARRAYSIZE(ssaaNames))) s.ssaa = ssaaIndex + 1;
    ImGui::EndDisabled();
    field_desc("Draws the game N times larger again, then shrinks it back down. "
               "Smooths edges but costs 4x / 9x / 16x the pixels. Fixed resolution only.");

    static const char* const msaaNames[] = { "Off", "MSAA 2x", "MSAA 4x", "MSAA 8x" };
    int msaaIndex = s.msaa >= 8 ? 3 : s.msaa >= 4 ? 2 : s.msaa >= 2 ? 1 : 0;
    field_label("ANTI-ALIASING");
    if (ImGui::Combo("##msaa", &msaaIndex, msaaNames, IM_ARRAYSIZE(msaaNames))) {
        s.msaa = msaaIndex == 0 ? 0 : (1 << msaaIndex);
    }
    field_desc("Smooths 3D polygon edges. Yoshi is mostly 2D so expect little visible change. "
               "RT64 cannot swap sample counts live, so this takes effect at next launch.");
    if (g_initial_msaa != s.msaa) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.20f, 1.0f));
        ImGui::TextUnformatted("Restart required to apply the new MSAA setting.");
        ImGui::PopStyleColor();
    }

    static const char* const up2dNames[] = { "Original", "Scaled only", "All" };
    field_label("UPSCALE 2D");
    ImGui::Combo("##up2d", &s.upscale2D, up2dNames, IM_ARRAYSIZE(up2dNames));
    field_desc("Which 2D sprites and backgrounds are drawn at the high resolution. "
               "Original is blocky but never seams; Scaled only is the default.");

    static const char* const filterNames[] = { "Nearest", "Linear", "Pixel scaling" };
    field_label("OUTPUT FILTER");
    ImGui::Combo("##filter", &s.filter, filterNames, IM_ARRAYSIZE(filterNames));
    field_desc("How the final picture is stretched to fit the window. Pixel scaling is recommended.");

    field_label("CRT FILTER");
    ImGui::SliderFloat("##crt", &s.crt, 0.0f, 1.0f, s.crt <= 0.0f ? "Off" : "%.2f");
    field_desc("Dark gaps between scanlines plus an aperture grille. Needs a tall window; "
               "fades out below ~3 window pixels per native line. F10 cycles off / 0.25 / 0.5 / 1.0.");

    field_label("OVERSCAN CROP (PIXELS)");
    ImGui::SliderInt("##crop", &s.crop, 0, 8);
    field_desc("Hides this many framebuffer pixels along each edge, like a TV. 2 is recommended.");

    field_label("WINDOW MODE");
    static const char* const modes[] = { "Windowed", "Borderless window", "Borderless fullscreen" };
    int mode = int(s.window_mode());
    if (ImGui::Combo("##mode", &mode, modes, IM_ARRAYSIZE(modes))) request_window_mode(WindowMode(mode));
    field_desc("F11 or Alt+Enter also toggles fullscreen while playing.");

    ImGui::PopItemWidth();

    // Live-apply only non-MSAA changes.
    const bool displayTouched =
        before.resolution != s.resolution || before.multiplier != s.multiplier ||
        before.ssaa != s.ssaa ||
        before.upscale2D != s.upscale2D || before.filter != s.filter;
    if (displayTouched && g_app != nullptr) {
        apply_display_settings(g_app);
    }
    if (before.crt != s.crt && g_app != nullptr) {
        g_app->enhancementConfig.presentation.crtStrength = s.crt;
        g_app->updateEnhancementConfig();
    }
}

void draw_about_tab() {
    heading("About");
    ImGui::TextUnformatted("Yoshi's Story Recomp");
    ImGui::TextDisabled("Native static recompilation using N64Recomp + RT64");
    ImGui::Spacing();
    ImGui::BulletText("Repo: github.com/damobeanrod/yoshis-story-recomp");
    ImGui::BulletText("RT64 submodule: github.com/rt64/rt64");
    ImGui::BulletText("N64ModernRuntime: github.com/N64Recomp/N64ModernRuntime");
    ImGui::Spacing();

    heading("RT64 patches applied in this build");
    ImGui::BulletText("0001 - S2DEX GBI1 object sprite commands");
    ImGui::BulletText("0003 - CRT filter in VI shader");
    ImGui::BulletText("0004 - S2DEX upscale strip heuristic (local)");
    ImGui::BulletText("0006 - storybook texture bounds");
    ImGui::Spacing();

    heading("In-game shortcuts");
    ImGui::BulletText("Esc / Back / Start + Back - settings");
    ImGui::BulletText("LB / RB or Page Up / Page Down - switch tabs");
    ImGui::BulletText("F1 - show or hide the menu bar");
#ifdef YOSHI_HAVE_GAME_PAUSE
    ImGui::BulletText("Pause - pause or resume, Ctrl+M - mute or unmute");
#endif
    ImGui::BulletText("F10 - cycle CRT filter (off / 0.25 / 0.5 / 1.0)");
    ImGui::BulletText("F11 or Alt+Enter - toggle fullscreen");
    ImGui::BulletText("F9 - dump the next display list to stderr");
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
    // Relaunch via execvp. SDL and our threads are torn down by exec.
    // Fallback: _exit(0) so the user can relaunch manually.
    char* argv[2] = { yoshi_argv0, nullptr };
    const char* path = yoshi_argv0 ? yoshi_argv0 : "yoshis_story_recomp";
    execvp(path, argv);
    fprintf(stderr, "[overlay] execvp failed, exiting instead\n");
    _exit(0);
}

void open_page(Page page) {
    g_page = page;
    g_visible = true;
    g_focus_content = true;
    g_capture_target = CaptureTarget::None;
}

void close_settings() {
    // Keep the dialog available on a failed write, with a way to exit.
    const bool saved = settings_save(g_settings_path);
    if (!saved && !g_save_failed) {
        g_save_failed = true;
        return;
    }
    g_visible = false;
    g_save_failed = false;
    g_capture_target = CaptureTarget::None;
}

bool menu_bar_visible() {
    if (g_menu_visibility >= 0) return g_menu_visibility != 0;
#ifdef YOSHI_HAVE_GAME_PAUSE
    if (game_pause::is_paused()) return true;
#endif
    return !g_settings.fullscreen || g_visible || g_menu_open;
}

void draw_menu_bar() {
    bool open = false;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9, 5));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 8));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    if (menu_bar_visible() && ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("Game")) {
            open = true;
#ifdef YOSHI_HAVE_GAME_PAUSE
            if (ImGui::MenuItem(game_pause::manual() ? "Resume game" : "Pause game", "Pause"))
                game_pause::toggle_manual();
#endif
            if (ImGui::MenuItem("Restart game")) g_action = Action::Restart;
#ifdef YOSHI_HAVE_ROM_PICKER
            if (ImGui::MenuItem("Select ROM...")) g_action = Action::SelectRom;
#endif
            ImGui::Separator();
            if (ImGui::MenuItem("Quit", "Alt+F4")) g_confirm_quit = true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Controllers")) {
            open = true;
            if (ImGui::MenuItem("Controller mapping...")) open_page(Page::Controls);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Video")) {
            open = true;
            if (ImGui::MenuItem("Video settings...")) open_page(Page::Video);
            ImGui::Separator();
            const auto mode = g_settings.window_mode();
            if (ImGui::MenuItem("Windowed", nullptr, mode == WindowMode::Windowed))
                request_window_mode(WindowMode::Windowed);
            if (ImGui::MenuItem("Borderless window", nullptr, mode == WindowMode::BorderlessWindow))
                request_window_mode(WindowMode::BorderlessWindow);
            if (ImGui::MenuItem("Borderless fullscreen", "F11", g_settings.fullscreen))
                request_window_mode(!g_settings.fullscreen ? WindowMode::BorderlessFullscreen :
                    g_settings.borderlessWindow ? WindowMode::BorderlessWindow : WindowMode::Windowed);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Audio")) {
            open = true;
            if (ImGui::MenuItem("Audio settings...")) open_page(Page::Audio);
#ifdef YOSHI_HAVE_GAME_PAUSE
            const char* shortcut = "Ctrl+M";
#else
            const char* shortcut = nullptr;
#endif
            if (ImGui::MenuItem(audio_get_muted() ? "Unmute" : "Mute", shortcut)) {
                audio_set_muted(!audio_get_muted());
                settings_save(g_settings_path);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Tools")) {
            open = true;
            if (ImGui::MenuItem("Open data folder")) g_action = Action::DataFolder;
            if (ImGui::MenuItem("Open save folder")) g_action = Action::SaveFolder;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            open = true;
            if (ImGui::MenuItem("About Yoshi's Story...")) open_page(Page::About);
            ImGui::EndMenu();
        }
        const char* hint = "F1  Hide menu";
#ifdef YOSHI_HAVE_GAME_PAUSE
        if (game_pause::is_paused()) hint = "Paused    |    F1  Hide menu";
#endif
        const float hint_x = ImGui::GetWindowWidth() - ImGui::CalcTextSize(hint).x - 14;
        if (hint_x > ImGui::GetCursorPosX() + 12) {
            ImGui::SetCursorPosX(hint_x);
            ImGui::TextDisabled("%s", hint);
        }
        ImGui::EndMainMenuBar();
    }
    ImGui::PopStyleVar(3);
    g_menu_open = open;
}

void draw_quit_confirmation() {
    if (!g_confirm_quit) return;
    if (!ImGui::IsPopupOpen("Quit game?")) ImGui::OpenPopup("Quit game?");
    const auto center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(.5f, .5f));
    if (ImGui::BeginPopupModal("Quit game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Any unsaved progress will be lost.");
        ImGui::Spacing();
        if (ImGui::Button("Cancel", ImVec2(120, 0)) || g_cancel_quit) {
            g_cancel_quit = g_confirm_quit = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Quit", ImVec2(120, 0))) g_action = Action::Quit;
        ImGui::EndPopup();
    }
    if (g_confirm_quit) g_menu_open = true;
}

void draw_settings_pages() {
    const auto& style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float quit_width = std::max(110.f, ImGui::CalcTextSize("Quit game").x + 2 * style.FramePadding.x);
    const float done_width = g_save_failed ? ImGui::CalcTextSize("Close anyway").x + 2 * style.FramePadding.x : quit_width;
    const float buttons = quit_width + done_width + spacing;
    const char* hint = g_save_failed ? "Could not save settings" :
        g_capture_target != CaptureTarget::None ? "Esc / Back cancels binding" :
        "LB / RB  Tabs     A  Select     B  Back";
    const bool compact = available < ImGui::CalcTextSize(hint).x + spacing + buttons;
    static const char* const labels[] = { "Video", "Audio", "Controls", "About" };
    const int count = int(Page::Count);
    const float width = (ImGui::GetContentRegionAvail().x - spacing * (count - 1)) / count;
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine();
        if (i == int(g_page)) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.16f, .43f, .25f, 1));
        const bool clicked = ImGui::Button(labels[i], ImVec2(width, 0));
        if (i == int(g_page)) ImGui::PopStyleColor();
        if (clicked) open_page(Page(i));
    }
    ImGui::PopItemFlag();
    ImGui::Separator();

    const bool separate_warning = compact && g_save_failed;
    const float footer = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2
                       + (separate_warning ? ImGui::GetTextLineHeightWithSpacing() : 0.f);
    ImGui::PushID(int(g_page));
    if (ImGui::BeginChild("##content", ImVec2(0, -footer), false, ImGuiWindowFlags_NavFlattened)) {
        if (g_focus_content) {
            // Focus the first widget without activating a slider's text editor.
            ImGui::SetWindowFocus();
            ImGui::NavInitWindow(ImGui::GetCurrentWindow(), true);
            ImGui::NavRestoreHighlightAfterMove();
            g_focus_content = false;
        }
        switch (g_page) {
            case Page::Video: draw_display_tab(); break;
            case Page::Audio: draw_audio_tab(); break;
            case Page::Controls: draw_controls_tab(); break;
            case Page::About: draw_about_tab(); break;
            default: break;
        }
    }
    ImGui::EndChild();
    ImGui::PopID();

    ImGui::Separator();
    if (separate_warning) ImGui::TextColored(ImVec4(1, .64f, .3f, 1), "%s", hint);
    if (!compact) {
        ImGui::AlignTextToFramePadding();
        if (g_save_failed) ImGui::TextColored(ImVec4(1, .64f, .3f, 1), "%s", hint);
        else ImGui::TextDisabled("%s", hint);
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - buttons);
    }
    if (ImGui::Button("Quit game", ImVec2(quit_width, 0))) g_confirm_quit = true;
    ImGui::SameLine();
    if (ImGui::Button(g_save_failed ? "Close anyway" : "Done", ImVec2(-1, 0))) close_settings();
}

void draw_overlay_window() {
    ImGuiIO& io = ImGui::GetIO();

    // Use the bigger font we added to the atlas on attach(). PushFont scales
    // the glyphs directly instead of up-sampling the default 13 px bitmap.
    if (g_overlay_font != nullptr) ImGui::PushFont(g_overlay_font);

    const ImVec2 displaySize = io.DisplaySize;
    // Leave room for all three binding columns at the default window size.
    float w = g_overlay_size.x > 0 ? g_overlay_size.x : std::min(displaySize.x * 0.94f, ImGui::GetFontSize() * 54.0f);
    float h = g_overlay_size.y > 0 ? g_overlay_size.y : displaySize.y * 0.86f;
    w = std::min(w, displaySize.x * 0.98f);
    h = std::min(h, displaySize.y * 0.98f);
    ImGui::SetNextWindowPos(ImVec2(displaySize.x * 0.5f, displaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(displaySize.x * 0.3f, displaySize.y * 0.3f),
                                        ImVec2(displaySize.x,       displaySize.y));

    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), displaySize, IM_COL32(0, 0, 0, 150));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 8));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 10));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20, 16));

    const bool open = ImGui::Begin("##yoshi_overlay", nullptr,
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    if (open) {
        // Remember the current size so re-opening uses the same dimensions.
        g_overlay_size = ImGui::GetWindowSize();
        draw_settings_pages();
    }
    ImGui::End();
    ImGui::PopStyleVar(6);
    if (g_overlay_font != nullptr) ImGui::PopFont();
}

} // namespace

static std::atomic<int> g_window_mode_request{-1};

void request_window_mode(WindowMode mode) {
    g_window_mode_request.store(int(mode));
}

namespace overlay {

void attach(RT64::Application& app) {
    std::scoped_lock guard(g_attach_mutex);
    if (g_attached) return;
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

    // Add a bigger font to the atlas while it is still mutable. The Vulkan
    // ImGui backend builds the atlas lazily on the first newFrame() call, so
    // adding here (before our first draw) is in time. FontGlobalScale cannot
    // enlarge the baked default 13 px bitmap convincingly, so we rasterise a
    // dedicated larger font and PushFont around our drawing.
    ImFontConfig cfg;
    int window_width = 0;
    SDL_GetWindowSize(g_sdl_window, &window_width, nullptr);
    cfg.SizePixels = std::clamp(window_width / 56.0f, 15.0f, 26.0f);
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    g_overlay_font = io.Fonts->AddFontDefault(&cfg);

    g_app = &app;
    g_attached = true;
    g_initial_msaa = g_settings.msaa;
    g_overlay_size = ImVec2(0, 0);   // use default on first open
}

void detach(RT64::Application& app) {
    std::scoped_lock guard(g_attach_mutex);
    if (g_visible.load(std::memory_order_acquire)) {
        settings_save(g_settings_path);
    }
    g_visible.store(false, std::memory_order_release);
    if (app.presentQueue != nullptr) {
        std::scoped_lock lock(app.presentQueue->inspectorMutex);
        app.presentQueue->inspector.reset();
    }
    g_app = nullptr;
    g_attached = false;
}

void draw(RT64::Application& app) {
    std::scoped_lock guard(g_attach_mutex);
    if (!g_attached) return;
    if (app.presentQueue == nullptr || app.framebufferGraphicsWorker == nullptr) return;
    std::scoped_lock lock(app.presentQueue->inspectorMutex);
    RT64::Inspector* inspector = app.presentQueue->inspector.get();
    if (inspector == nullptr) return;

    inspector->newFrame(app.framebufferGraphicsWorker.get());
    ImGui::PushStyleColor(ImGuiCol_WindowBg,        ImVec4(.055f, .095f, .075f, .98f));
    ImGui::PushStyleColor(ImGuiCol_Border,          ImVec4(.25f, .35f, .29f, 1));
    ImGui::PushStyleColor(ImGuiCol_PopupBg,         ImVec4(.08f, .13f, .10f, 1));
    ImGui::PushStyleColor(ImGuiCol_MenuBarBg,       ImVec4(.055f, .095f, .075f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button,          ImVec4(.13f, .22f, .17f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,   ImVec4(.19f, .37f, .24f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,    ImVec4(.19f, .48f, .26f, 1));
    ImGui::PushStyleColor(ImGuiCol_FrameBg,         ImVec4(.11f, .17f, .14f, 1));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,  ImVec4(.16f, .30f, .20f, 1));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,   ImVec4(.18f, .36f, .23f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,   ImVec4(.17f, .36f, .23f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,    ImVec4(.18f, .41f, .22f, 1));
    ImGui::PushStyleColor(ImGuiCol_Header,          ImVec4(.13f, .29f, .19f, 1));
    ImGui::PushStyleColor(ImGuiCol_CheckMark,       ImVec4(.53f, .88f, .56f, 1));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab,      ImVec4(.53f, .88f, .56f, 1));
    ImGui::PushStyleColor(ImGuiCol_NavHighlight,    ImVec4(.68f, .98f, .63f, 1));
    draw_menu_bar();
    if (g_visible) draw_overlay_window();
    draw_quit_confirmation();
    ImGui::PopStyleColor(16);
    inspector->endFrame();
}

void process_actions() {
    // Capture and controller selection can consume or filter the release of a
    // held shortcut button. Discard that press before polling the next events.
    if (g_shortcut_device >= 0) {
        std::scoped_lock guard(g_attach_mutex);
        bool cancel = g_capture_target != CaptureTarget::None;
#if __has_include("controller_devices.h")
        cancel = cancel || g_shortcut_device != input_current_controller_id();
#endif
        if (cancel) reset_shortcut();
    }

    const int request = g_window_mode_request.exchange(-1);
    if (request >= 0 && g_sdl_window) {
        const auto mode = WindowMode(request);
        const bool fullscreen = mode == WindowMode::BorderlessFullscreen;
        if (SDL_SetWindowFullscreen(g_sdl_window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) == 0) {
            // Serialize the settings update with the overlay on the render thread.
            std::scoped_lock guard(g_attach_mutex);
            g_settings.fullscreen = fullscreen;
            if (!fullscreen) {
                g_settings.borderlessWindow = mode == WindowMode::BorderlessWindow;
                SDL_SetWindowBordered(g_sdl_window, g_settings.borderlessWindow ? SDL_FALSE : SDL_TRUE);
            }
            settings_save(g_settings_path);
        } else {
            fprintf(stderr, "[display] Window mode change failed: %s\n", SDL_GetError());
        }
    }

    const auto action = g_action.exchange(Action::None);
    if (action == Action::None) return;

    if (action == Action::Restart || action == Action::Quit) {
        std::scoped_lock guard(g_attach_mutex);
        settings_save(g_settings_path);
        if (action == Action::Restart) restart_game();
        else _exit(0);
    }
#ifdef YOSHI_HAVE_ROM_PICKER
    if (action == Action::SelectRom) {
#ifdef YOSHI_HAVE_GAME_PAUSE
        const bool paused = game_pause::is_paused();
        game_pause::set_paused(true);
        audio_set_paused(true);
#endif
        // All accepted files normalize to the same verified ROM.
        ensure_rom(g_settings_path.parent_path(), g_sdl_window, true);
#ifdef YOSHI_HAVE_GAME_PAUSE
        game_pause::set_paused(paused);
        audio_set_paused(paused);
#endif
        return;
    }
#endif
    if (action == Action::DataFolder || action == Action::SaveFolder) {
        auto dir = g_settings_path.parent_path();
        if (action == Action::SaveFolder) dir /= "saves";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        // SDL_OpenURL expects a URI, including when the directory contains
        // spaces, percent signs or a literal '#'.
        std::string uri = "file://";
        constexpr char hex[] = "0123456789ABCDEF";
        for (unsigned char c : dir.generic_string()) {
            if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') uri += c;
            else { uri += '%'; uri += hex[c >> 4]; uri += hex[c & 15]; }
        }
        if (ec || SDL_OpenURL(uri.c_str()) != 0)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Yoshi's Story", "Could not open the folder.", g_sdl_window);
    }
}

bool handle_event(SDL_Event* event) {
    // Serialize capture state with draw_controls_tab on the graphics thread.
    std::scoped_lock guard(g_attach_mutex);
    if (!g_attached || event == nullptr || event->type == SDL_QUIT) return false;

    const auto current = input_current_controller_id();
    auto* pad = SDL_GameControllerFromInstanceID(current);
    const auto selected = pad && SDL_GameControllerGetAttached(pad) ? current : -1;
    if (g_navigation_controller != selected) {
        // An unplugged controller can leave keys held without a final release.
        g_navigation_controller = selected;
        if (g_capture_target == CaptureTarget::Controller) g_capture_target = CaptureTarget::None;
        std::scoped_lock lock(g_app->presentQueue->inspectorMutex);
        for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadRStickDown; ++key)
            ImGui::GetIO().AddKeyEvent(ImGuiKey(key), false);
    }
    if ((event->type == SDL_CONTROLLERBUTTONDOWN || event->type == SDL_CONTROLLERBUTTONUP) &&
        event->cbutton.which != selected) return true;
    if (event->type == SDL_CONTROLLERAXISMOTION && event->caxis.which != selected) return true;

    // Capture the next key, button or axis movement from the active device to
    // apply as a new binding. Takes priority over all other event handling so
    // that Esc cancels capture rather than closing the overlay.
    if (g_capture_target != CaptureTarget::None) {
        auto& binding = g_settings.bindings.actions[g_capture_action_idx];
        if ((event->type == SDL_KEYDOWN && event->key.keysym.scancode == SDL_SCANCODE_ESCAPE) ||
            (event->type == SDL_CONTROLLERBUTTONDOWN && event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK)) {
            g_capture_target = CaptureTarget::None;
            return true;
        }
        if (g_capture_target == CaptureTarget::Keyboard && event->type == SDL_KEYDOWN && !event->key.repeat) {
            binding.key = event->key.keysym.scancode;
        } else if (g_capture_target == CaptureTarget::Controller && event->type == SDL_CONTROLLERBUTTONDOWN) {
            binding.bind_button(event->cbutton.button);
        } else if (g_capture_target != CaptureTarget::Controller || event->type != SDL_CONTROLLERAXISMOTION ||
                   !g_axis_capture.motion(event->caxis.axis, event->caxis.value / 32767.f, binding)) {
            return true;
        }
        g_capture_target = CaptureTarget::None;
        settings_save(g_settings_path);
        return true;
    }

    if (event->type == SDL_QUIT) return false;
    std::scoped_lock lock(g_app->presentQueue->inspectorMutex);
    const bool button = event->type == SDL_CONTROLLERBUTTONDOWN || event->type == SDL_CONTROLLERBUTTONUP;
    const bool key_down = event->type == SDL_KEYDOWN && !event->key.repeat;
    const bool pad_down = event->type == SDL_CONTROLLERBUTTONDOWN;
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool editing = popup || ImGui::IsAnyItemActive();

    // Never combine two devices or leave a disconnected Back button held.
    if ((event->type == SDL_CONTROLLERDEVICEREMOVED && event->cdevice.which == g_shortcut_device) ||
        (event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_FOCUS_LOST) ||
        (button && event->cbutton.which != g_shortcut_device)) {
        reset_shortcut(button ? event->cbutton.which : -1);
    }
    if (button && (event->cbutton.button == SDL_CONTROLLER_BUTTON_START ||
                   event->cbutton.button == SDL_CONTROLLER_BUTTON_BACK)) {
        const bool start = event->cbutton.button == SDL_CONTROLLER_BUTTON_START;
        const bool shortcut = g_shortcut.button(start, pad_down);
        g_shortcut_blocks_input = g_shortcut.blocks_gameplay();
        if (shortcut) {
            if (g_confirm_quit) g_cancel_quit = true;
            else toggle();
            return true;
        }
        if (!start || g_shortcut_blocks_input) return true;
    }

    const bool capture = g_visible || g_menu_open;
    const int menuButton = capture || g_confirm_quit ? menu_button(*event) : SDL_CONTROLLER_BUTTON_INVALID;
    const bool back = (key_down && event->key.keysym.scancode == SDL_SCANCODE_ESCAPE) ||
                      (pad_down && menuButton == SDL_CONTROLLER_BUTTON_B && (g_visible || g_confirm_quit));
    if (back && g_confirm_quit) {
        g_cancel_quit = true;
        return true;
    }
    if (back && !editing) {
        toggle();
        return true;
    }
    if (key_down && event->key.keysym.scancode == SDL_SCANCODE_F1) {
        g_menu_visibility = menu_bar_visible() ? 0 : 1;
        if (g_menu_open && !g_confirm_quit) ImGui::ClosePopupToLevel(0, true);
        return true;
    }

    if (g_visible && !editing) {
        const bool previous = (key_down && event->key.keysym.scancode == SDL_SCANCODE_PAGEUP) ||
                              (pad_down && event->cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        const bool next = (key_down && event->key.keysym.scancode == SDL_SCANCODE_PAGEDOWN) ||
                          (pad_down && event->cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        if (previous || next) {
            open_page(Page((int(g_page) + int(Page::Count) + (next ? 1 : -1)) % int(Page::Count)));
            return true;
        }
    }

    // The menu must see mouse motion and clicks even with settings closed.
    if (auto* inspector = g_app->presentQueue->inspector.get()) inspector->handleSdlEvent(event);
    if (capture) feed_controller_to_imgui(*event, menuButton);
    return capture;
}

void toggle() {
    if (g_visible) close_settings();
    else open_page(g_page);
}

bool is_visible() {
    return g_visible || g_menu_open || g_shortcut_blocks_input;
}

} // namespace overlay
