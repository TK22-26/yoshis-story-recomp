// Exercise all settings entry points in one game window without a ROM or GPU.
// The host below supplies audio/window hooks; SDL and ImGui are the real ones.
#include "../src/windows/overlay.cpp"
#include "backends/imgui_impl_sdlrenderer2.h"
#include <iostream>
#include <string_view>

SDL_Window* g_sdl_window = nullptr;
std::filesystem::path g_settings_path;
static input::Controllers controllers;
static int quit_requests = 0;
static SDL_JoystickID reversed_pad_id = -1;
static SDL_Renderer* game_renderer = nullptr;
static bool settings_open() { return g_visible.load(); }
static std::string_view help_title() { return g_help.title ? g_help.title : ""; }
void apply_display_settings(RT64::Application*, bool) {}
void audio_set_paused(bool) {}
void audio_set_volume(float value) { g_settings.volume = value; }
float audio_get_volume() { return g_settings.volume; }
void audio_set_muted(bool value) { g_settings.muted = value; }
bool audio_get_muted() { return g_settings.muted; }
bool ensure_rom(const std::filesystem::path&, SDL_Window*, bool) { return false; }
SDL_JoystickID input_current_controller_id() { return controllers.id(); }
input::ControllerState input_current_controller_state() { return controllers.state(); }
std::vector<input::ControllerDevice> input_controllers() { return controllers.devices(); }
const char* input_current_controller_name() {
    return controllers.get() ? SDL_GameControllerName(controllers.get()) : nullptr;
}
SDL_GameControllerType input_current_controller_type() {
    return controllers.get() ? SDL_GameControllerGetType(controllers.get()) : SDL_CONTROLLER_TYPE_UNKNOWN;
}
void input_select_controller(const std::string& key) { g_settings.controller = key; controllers.refresh(key); }

static void require(bool ok, const char* message) {
    if (!ok) { std::cerr << message << ": " << SDL_GetError() << '\n'; std::exit(1); }
}
static void frame(int count = 3) {
    for (int i = 0; i < count; ++i) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_CONTROLLERDEVICEADDED || event.type == SDL_CONTROLLERDEVICEREMOVED)
                controllers.refresh(g_settings.controller);
            overlay::route_event(&event);
        }
        // Observe the real queued exit action without terminating this test.
        if (g_menu_action.load() == Action::Quit) {
            ++quit_requests;
            g_menu_action.store(Action::None);
        }
        overlay::process_actions();
        // Use the same UI preparation/drawing as RT64, with a software backend
        // on the existing game window so this regression test needs no GPU.
        {
            ScopedContext context(g_game_context);
            prepare_game_ui();
            ImGui_ImplSDLRenderer2_NewFrame();
            ImGui_ImplSDL2_NewFrame();
            // Virtual taps last three frames. Use a fixed clock so software
            // rendering or a slow CI host cannot turn taps into key repeats.
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            draw_game_ui();
            ImGui::Render();
            SDL_SetRenderDrawColor(game_renderer, 35, 50, 70, 255);
            SDL_RenderClear(game_renderer);
            ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData());
            SDL_RenderPresent(game_renderer);
        }
    }
}
static void button(SDL_Joystick* pad, SDL_GameControllerButton button, bool down) {
    // The test presses the printed label. Simulate a driver that sends
    // the opposite SDL code, independently of the menu's own translation.
    if (SDL_JoystickInstanceID(pad) == reversed_pad_id) {
        if (button == SDL_CONTROLLER_BUTTON_A) button = SDL_CONTROLLER_BUTTON_B;
        else if (button == SDL_CONTROLLER_BUTTON_B) button = SDL_CONTROLLER_BUTTON_A;
    }
    require(SDL_JoystickSetVirtualButton(pad, button, down) == 0, "Set virtual button");
    SDL_JoystickUpdate();
    frame();
}
static void tap(SDL_Joystick* pad, SDL_GameControllerButton value) {
    button(pad, value, true);
    button(pad, value, false);
}
static void point_at(int x, int y, bool click = false) {
    SDL_Event motion{};
    motion.type = SDL_MOUSEMOTION;
    motion.motion.windowID = SDL_GetWindowID(g_sdl_window);
    motion.motion.x = x;
    motion.motion.y = y;
    SDL_PushEvent(&motion);
    frame(2);
    if (!click) return;
    for (auto type : {SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP}) {
        SDL_Event event{};
        event.type = type;
        event.button.windowID = motion.motion.windowID;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        event.button.x = x;
        event.button.y = y;
        SDL_PushEvent(&event);
        frame();
    }
}
static ImGuiID focused() {
    ScopedContext context(g_game_context);
    return ImGui::GetCurrentContext()->NavId;
}
static void check_row_outline() {
    const auto* window = ImGui::GetCurrentContext()->NavWindow;
    require(window != nullptr, "Focused settings list exists");
    const auto& rect = window->NavRectRel[ImGuiNavLayer_Main];
    // A clip right on the edge of the 4 px focus ring loses the outer pixels
    // of the stroke when a renderer rounds its scissor to whole pixels.
    for (const auto& cmd : window->DrawList->CmdBuffer) {
        if (cmd.ElemCount && cmd.ClipRect.x <= window->Pos.x + rect.Min.x - 5 &&
            cmd.ClipRect.y <= window->Pos.y + rect.Min.y - 5 &&
            cmd.ClipRect.z >= window->Pos.x + rect.Max.x + 5 &&
            cmd.ClipRect.w >= window->Pos.y + rect.Max.y + 5)
            return;
    }
    require(false, "The focused row has room for the full outline on every side");
}
static void screenshot(const char* name) {
    if (!SDL_getenv("YOSHI_TEST_SCREENSHOTS")) return;
    auto* renderer = game_renderer;
    int w, h;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    auto* surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    require(surface != nullptr, "Create screenshot");
    require(SDL_RenderReadPixels(renderer, nullptr, surface->format->format, surface->pixels, surface->pitch) == 0,
            "Read settings screenshot");
    const std::string path = reversed_pad_id >= 0 ? std::string("reversed-") + name : name;
    require(SDL_SaveBMP(surface, path.c_str()) == 0, "Save settings screenshot");
    SDL_FreeSurface(surface);
}

int main(int argc, char** argv) {
    const bool reversed_pad = argc == 2 && std::string_view(argv[1]) == "--reverse-ab";
    SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    require(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) == 0, "Initialize SDL");
    g_sdl_window = SDL_CreateWindow("Settings test", 0, 0, 1040, 800, SDL_WINDOW_HIDDEN);
    require(g_sdl_window != nullptr, "Create host window");
    g_settings_path = std::filesystem::current_path() /
        (reversed_pad ? "settings-reversed-test.ini" : "settings-window-test.ini");
    input_bindings_reset_defaults(g_settings.bindings);
    SDL_VirtualJoystickDesc desc{};
    desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes = SDL_CONTROLLER_AXIS_MAX;
    desc.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    desc.axis_mask = (1 << SDL_CONTROLLER_AXIS_MAX) - 1;
    desc.button_mask = (1 << SDL_CONTROLLER_BUTTON_MAX) - 1;
    desc.name = "Settings test controller";
    const int index = SDL_JoystickAttachVirtualEx(&desc);
    require(index >= 0, "Attach virtual controller");
    auto* pad = SDL_JoystickOpen(index);
    require(pad != nullptr, "Open virtual controller");
    controllers.refresh("");
    for (const auto& device : controllers.devices()) {
        if (device.id == SDL_JoystickInstanceID(pad)) { input_select_controller(device.key); break; }
    }
    require(controllers.id() == SDL_JoystickInstanceID(pad), "Select the virtual controller");
    const auto pad_key = g_settings.controller;
    if (reversed_pad) {
        reversed_pad_id = controllers.id();
        input_select_controller(""); // Test Automatic too.
    }
    RT64::ApplicationConfiguration config{};
    config.detectDataPath = false;
    RT64::Application app(RT64::Application::Core{}, config);
    app.presentQueue = std::make_unique<RT64::PresentQueue>();
    g_app = &app;
    g_game_context = ImGui::CreateContext();
    game_renderer = SDL_CreateRenderer(g_sdl_window, -1, SDL_RENDERER_SOFTWARE);
    require(game_renderer != nullptr, "Create game test renderer");
    ImGui_ImplSDL2_InitForSDLRenderer(g_sdl_window, game_renderer);
    ImGui_ImplSDLRenderer2_Init(game_renderer);
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::GetIO().IniFilename = nullptr;
    initialize_game_ui();
    frame();
    auto* atlas = ImGui::GetIO().Fonts;
    require(atlas->Flags & ImFontAtlasFlags_NoPowerOfTwoHeight, "Avoid padding the menu texture");
    std::cout << "Game UI atlas: " << atlas->TexWidth << " x " << atlas->TexHeight << '\n';
    for (const auto* font : g_menu_fonts.fonts) {
        for (ImWchar ch = ' '; ch <= '~'; ++ch)
            require(font->FindGlyphNoFallback(ch) != nullptr, "Menu characters at every DPI");
    }
    for (ImWchar ch = ' '; ch <= '~'; ++ch)
        require(g_overlay_fonts.heading->FindGlyphNoFallback(ch) != nullptr, "Help heading characters");
    require(ImGui::GetDrawData()->TotalVtxCount > 0, "The windowed menu is visible");
    SDL_Event menuKey{};
    menuKey.type = SDL_KEYDOWN;
    menuKey.key.windowID = SDL_GetWindowID(g_sdl_window);
    menuKey.key.keysym.scancode = SDL_SCANCODE_F1;
    menuKey.key.keysym.sym = SDLK_F1;
    SDL_PushEvent(&menuKey);
    frame();
    require(ImGui::GetDrawData()->TotalVtxCount == 0, "No UI geometry after hiding the menu");
    SDL_PushEvent(&menuKey);
    frame();
    require(ImGui::GetDrawData()->TotalVtxCount > 0, "F1 restores the menu");

    tap(pad, SDL_CONTROLLER_BUTTON_START);
    require(!settings_open(), "Start alone must not open settings");
    button(pad, SDL_CONTROLLER_BUTTON_START, true);
    button(pad, SDL_CONTROLLER_BUTTON_BACK, true);
    require(settings_open() && game_pause::is_paused(), "Start + Back opens settings and pauses the game");
    require(g_gamepad_hints && ImGui::GetCurrentContext() == g_game_context,
            "Start + Back keeps the game context and shows controller prompts");
    require(SDL_GetWindowFromID(SDL_GetWindowID(g_sdl_window) + 1) == nullptr,
            "Opening the controller overlay must not create another SDL window");
    button(pad, SDL_CONTROLLER_BUTTON_START, false);
    button(pad, SDL_CONTROLLER_BUTTON_BACK, false);
    SDL_SetWindowSize(g_sdl_window, 1040, 800);
    frame();
    require(focused() != 0, "First Video control receives focus automatically");
    if (reversed_pad) {
        tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
        require(help_title() == "Reverse A/B", "Device settings are at the top of Controls");
        const auto original = g_settings;
        // Before correction the button marked B selects the switch.
        button(pad, SDL_CONTROLLER_BUTTON_B, true);
        frame(5);
        require(g_settings.reversed_ab.contains(pad_key), "Reverse A/B is reachable by D-pad");
        button(pad, SDL_CONTROLLER_BUTTON_B, false);
        require(!ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) && !ImGui::IsKeyDown(ImGuiKey_GamepadFaceRight),
                "Changing order while holding confirm releases both navigation keys");
        require(g_saved_settings.reversed_ab.contains(pad_key), "Reversal alone triggers autosave");
        auto expected = original;
        expected.reversed_ab.insert(pad_key);
        require(same_settings(g_settings, expected), "Correction preserves all gameplay bindings");
        require(overlay::button_label(SDL_CONTROLLER_BUTTON_A, true) == SDL_CONTROLLER_BUTTON_B &&
                overlay::button_label(SDL_CONTROLLER_BUTTON_B, true) == SDL_CONTROLLER_BUTTON_A &&
                overlay::button_label(SDL_CONTROLLER_BUTTON_X, true) == SDL_CONTROLLER_BUTTON_X &&
                overlay::button_label(SDL_CONTROLLER_BUTTON_Y, true) == SDL_CONTROLLER_BUTTON_Y,
                "Only A and B change labels");
        screenshot("settings-labels.bmp");
        tap(pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        tap(pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    }
    const auto initialFocus = focused();
    require(help_title() == "Window mode", "First description matches the focused Video setting");
    check_row_outline();
    screenshot("settings-video.bmp");
    SDL_SetWindowSize(g_sdl_window, 640, 480);
    frame();
    require(g_overlay_size.x <= 640 && g_overlay_size.y <= 480 &&
            ImGui::GetCurrentContext()->NavWindow->ScrollMax.x == 0,
            "Small windows fit both columns without horizontal scrolling");
    check_row_outline();
    require(sw::row_gap(5) * sw::scale() >= 5.99f, "Adjacent rows leave space for the focus ring");
    screenshot("settings-640.bmp");
    SDL_SetWindowSize(g_sdl_window, 1040, 800);
    frame();
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    require(focused() != initialFocus && help_title() == "Resolution", "Down changes row and description");
    const auto originalResolution = resolution_index(g_settings);
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    require(resolution_index(g_settings) != originalResolution && help_title() == "Resolution",
            "Right adjusts the selected value in place");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    require(resolution_index(g_settings) == originalResolution, "Left restores the previous value");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    {
        ScopedContext context(g_game_context);
        require(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel),
                "A opens the focused resolution dropdown");
    }
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(settings_open(), "B dismisses dropdown without closing settings");
    {
        ScopedContext context(g_game_context);
        require(!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel),
                "B dismissed dropdown");
    }

    // Supersampling is disabled while Fit window is selected.
    for (int i = 0; i < 5; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    require(help_title() == "Overscan crop", "D-pad skips disabled rows");
    const int oldCrop = g_settings.crop;
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    require(g_settings.crop == oldCrop + 1, "One step increases the crop by a single pixel");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(g_settings.crop == oldCrop && settings_open(), "Finish editing without closing the overlay");
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    require(g_active == int(Page::Audio), "RB changes to Audio");
    int w, h;
    SDL_GetWindowSize(g_sdl_window, &w, &h);
    require(w == 1040 && h == 800, "Tabs keep a stable window size");
    require(help_title() == "Master volume", "Audio tab starts at volume");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    require(g_settings.volume < 1.f, "Controller changes volume");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    {
        ScopedContext context(g_game_context);
        require(ImGui::IsAnyItemActive(), "A starts slider editing");
    }
    const float volume = g_settings.volume;
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    require(g_settings.volume < volume, "D-pad adjusts active volume slider");
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(settings_open(), "B finishes slider editing without closing settings");
    screenshot("settings-audio.bmp");

    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    require(g_active == int(Page::Controls) && focused(), "RB opens Controls with focus");
    require(help_title() == "Active controller", "Controls tab starts at the active device");
    screenshot("settings-devices.bmp");
    for (int i = 0; i < 2; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    require(help_title() == "Dead zone", "Stick settings follow controller options");
    const float oldDeadzone = g_settings.bindings.deadzone;
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    require(std::fabs(g_settings.bindings.deadzone - oldDeadzone - .01f) < .0001f,
            "One step increases the dead zone by 0.01");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    for (int i = 0; i < 3; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    require(help_title() == "A button", "Binding grid follows device and analog settings");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    require(g_capture_target == CaptureTarget::Controller, "A starts controller rebinding");
    tap(pad, SDL_CONTROLLER_BUTTON_BACK);
    require(g_capture_target == CaptureTarget::None && settings_open(), "Back cancels rebinding without closing");
    if (reversed_pad) {
        tap(pad, SDL_CONTROLLER_BUTTON_A);
        tap(pad, SDL_CONTROLLER_BUTTON_A);
        require(g_settings.bindings.actions[0].btn == SDL_CONTROLLER_BUTTON_B, "Capture raw A input");
        tap(pad, SDL_CONTROLLER_BUTTON_A);
        tap(pad, SDL_CONTROLLER_BUTTON_B);
        require(settings_open() && g_settings.bindings.actions[0].btn == SDL_CONTROLLER_BUTTON_A,
                "Capture raw B input instead of backing out");
    }
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    tap(pad, SDL_CONTROLLER_BUTTON_X);
    require(g_settings.bindings.actions[0].btn == SDL_CONTROLLER_BUTTON_X, "Controller binding changes");
    screenshot("settings-controls.bmp");
    for (int i = 0; i < 17; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    {
        ScopedContext context(g_game_context);
        auto* window = ImGui::GetCurrentContext()->NavWindow;
        require(window && window->Scroll.y > 0, "Controller navigation scrolls the full binding list");
        require(ImGui::FindWindowByName("##native-settings")->Scroll.y == 0, "Header stays fixed during navigation");
    }
    // Navigate back up after scrolling through the bindings. The first
    // control must bring its section heading back into view as well.
    for (int i = 0; i < 22; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_UP);
    require(help_title() == "Active controller", "Navigation returns to the first controller setting");
    require(ImGui::GetCurrentContext()->NavWindow->Scroll.y == 0, "Controller heading is fully visible on return");
    screenshot("settings-return-top.bmp");
    SDL_SetWindowSize(g_sdl_window, 760, 560);
    frame();
    screenshot("settings-small.bmp");
    SDL_SetWindowSize(g_sdl_window, 1040, 800);
    frame();
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    require(g_active == int(Page::About), "RB opens About");
    screenshot("settings-about.bmp");
    for (const char* title : {"RT64 renderer", "N64ModernRuntime", "Credits & shortcuts"}) {
        tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
        require(help_title() == title, "About shows the three projects followed by credits");
    }
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    require(g_about_details, "A opens credits");
    for (int i = 0; i < 4; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    {
        ScopedContext context(g_game_context);
        require(ImGui::GetCurrentContext()->NavWindow->Scroll.y > 0, "Controller scrolls the credits page");
    }
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(!g_about_details && settings_open(), "B returns from credits to About");
    for (int i = 0; i < 4; ++i) tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    {
        ScopedContext context(g_game_context);
        auto* root = ImGui::FindWindowByName("##native-settings");
        const auto quit = ImHashStr("##button", 0, ImHashStr("##quit", 0, root->ID));
        require(focused() == quit, "Quit is reachable beside Return to game");
    }
    button(pad, SDL_CONTROLLER_BUTTON_A, true);
    frame(8);
    require(g_quit_confirmation && quit_requests == 0, "Holding A to open Quit cannot confirm it");
    screenshot("settings-quit-confirmation.bmp");
    button(pad, SDL_CONTROLLER_BUTTON_A, false);
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    require(g_active == int(Page::About) && g_quit_confirmation, "Confirmation blocks tab changes");
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(!g_quit_confirmation && settings_open() && quit_requests == 0, "B cancels Quit and keeps settings open");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    require(g_quit_confirmation, "Quit can be reopened after cancellation");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    require(!g_quit_confirmation && quit_requests == 0, "Cancel is the default confirmation selection");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    require(!g_quit_confirmation && quit_requests == 1, "Only selecting Quit game queues an exit");
    tap(pad, SDL_CONTROLLER_BUTTON_A);
    SDL_Event cancelQuit{};
    cancelQuit.type = SDL_KEYDOWN;
    cancelQuit.key.windowID = SDL_GetWindowID(g_sdl_window);
    cancelQuit.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
    cancelQuit.key.keysym.sym = SDLK_ESCAPE;
    SDL_PushEvent(&cancelQuit);
    frame();
    require(!g_quit_confirmation && settings_open() && quit_requests == 1, "Escape cancels Quit without closing settings");
    screenshot("settings-about.bmp");
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    require(g_active == int(Page::Display), "RB wraps to Video");
    tap(pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    require(g_active == int(Page::About), "LB wraps to About");

    // Closing with the reverse chord must not immediately reopen or leak Start.
    button(pad, SDL_CONTROLLER_BUTTON_BACK, true);
    button(pad, SDL_CONTROLLER_BUTTON_START, true);
    require(!settings_open() && overlay::is_visible(), "Closing chord suppresses held gameplay inputs");
    button(pad, SDL_CONTROLLER_BUTTON_BACK, false);
    button(pad, SDL_CONTROLLER_BUTTON_START, false);
    require(!overlay::is_visible() && !game_pause::is_paused(), "Releasing closing chord resumes input");
    button(pad, SDL_CONTROLLER_BUTTON_BACK, true);
    button(pad, SDL_CONTROLLER_BUTTON_START, true);
    require(settings_open() && game_pause::is_paused() && g_gamepad_hints,
            "Back followed by Start opens the same overlay");
    button(pad, SDL_CONTROLLER_BUTTON_START, false);
    button(pad, SDL_CONTROLLER_BUTTON_BACK, false);
    require(settings_open(), "Releasing the opening chord leaves settings open");
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(!settings_open() && !game_pause::is_paused(), "B returns to play after Back + Start");
    const auto savedVolume = g_settings.volume;
    g_settings = YoshiSettings{};
    settings_load(g_settings_path);
    require(std::fabs(g_settings.volume - savedVolume) < .001f &&
            g_settings.bindings.actions[0].btn == SDL_CONTROLLER_BUTTON_X, "Volume and rebinding persist");

    require(g_settings.reversed_ab.contains(pad_key) == reversed_pad, "Menu order persists by device");
    open_page(Page::Audio);
    frame();
    require(settings_open() && g_active == int(Page::Audio), "Audio menu opens the in-game Audio tab");
    tap(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    require(g_settings.volume < savedVolume, "Changing audio works from the menu bar too");
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(!settings_open(), "B closes settings opened through the menu bar");
    game_pause::toggle_manual();
    tap(pad, SDL_CONTROLLER_BUTTON_BACK);
    require(settings_open(), "Back tap still opens unified settings");
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    tap(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    const auto beforeStick = focused();
    SDL_JoystickSetVirtualAxis(pad, SDL_CONTROLLER_AXIS_LEFTY, 30000);
    SDL_JoystickUpdate();
    frame();
    require(focused() != beforeStick, "Left stick navigates settings");
    SDL_JoystickSetVirtualAxis(pad, SDL_CONTROLLER_AXIS_LEFTY, 0);
    SDL_JoystickUpdate();
    frame();
    button(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN, true);
    SDL_JoystickSetVirtualAxis(pad, SDL_CONTROLLER_AXIS_LEFTY, 30000);
    SDL_JoystickUpdate();
    frame();
    SDL_JoystickSetVirtualAxis(pad, SDL_CONTROLLER_AXIS_LEFTY, 0);
    SDL_JoystickUpdate();
    frame();
    {
        ScopedContext context(g_game_context);
        require(ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown), "Releasing stick preserves held D-pad input");
    }
    button(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN, false);
    tap(pad, SDL_CONTROLLER_BUTTON_B);
    require(!settings_open() && game_pause::is_paused(), "Closing settings preserves a manual pause");

    if (reversed_pad) {
        desc.name = "Second controller";
        const int second = SDL_JoystickAttachVirtualEx(&desc);
        require(second >= 0, "Attach second controller");
        auto* other = SDL_JoystickOpen(second);
        require(other != nullptr, "Open second controller");
        frame();
        const auto other_key = overlay::device_key(input_controllers(), SDL_JoystickInstanceID(other));
        require(!other_key.empty() && other_key != pad_key, "Independent controller keys");
        input_select_controller(other_key);
        tap(other, SDL_CONTROLLER_BUTTON_BACK);
        require(settings_open(), "Second pad opens settings");
        tap(other, SDL_CONTROLLER_BUTTON_B);
        require(!settings_open(), "Second pad keeps its standard B button");
        input_select_controller(pad_key);
        SDL_JoystickClose(other);
        SDL_JoystickDetachVirtual(second);

        open_page(Page::Controls);
        frame();
        tap(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
        require(help_title() == "Reverse A/B", "Device settings are at the top of Controls");
        tap(pad, SDL_CONTROLLER_BUTTON_A);
        require(settings_open() && g_settings.reversed_ab.empty(), "Original pad can turn reversal off");
        tap(pad, SDL_CONTROLLER_BUTTON_A); // Printed A now sends the standard Back action.
        require(!settings_open(), "Standard order takes effect immediately");
        settings_load(g_settings_path);
        require(g_settings.reversed_ab.empty(), "Turning off reversal persists");
    }
    tap(pad, SDL_CONTROLLER_BUTTON_BACK);
    button(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN, true);
    button(pad, SDL_CONTROLLER_BUTTON_BACK, true);
    SDL_JoystickClose(pad);
    SDL_JoystickDetachVirtual(index);
    frame();
    require(settings_open() && !g_shortcut_blocks_input.load(), "Disconnect clears a held settings chord");
    {
        ScopedContext context(g_game_context);
        require(!ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown), "Disconnect releases navigation buttons");
    }
    SDL_Event escape{};
    escape.type = SDL_KEYDOWN;
    escape.key.windowID = SDL_GetWindowID(g_sdl_window);
    escape.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
    escape.key.keysym.sym = SDLK_ESCAPE;
    SDL_PushEvent(&escape);
    frame();
    require(!settings_open(), "Keyboard can close settings after controller disconnect");
    // Each menu entry opens its own tab in the game, even without a controller.
    game_pause::toggle_manual();
    const char* titles[] = {"Window mode", "Master volume", "Active controller", "Project"};
    for (int page = 0; page < int(Page::Count); ++page) {
        open_page(Page(page));
        frame();
        require(ImGui::GetCurrentContext() == g_game_context &&
                SDL_GetWindowFromID(SDL_GetWindowID(g_sdl_window) + 1) == nullptr,
                "No settings entry point creates a second SDL window or ImGui context");
        require(settings_open() && game_pause::is_paused() && g_active == page && help_title() == titles[page],
                "Menu opens the requested tab with its first description");
        if (page == int(Page::Controls)) screenshot("settings-no-controller.bmp");
        SDL_PushEvent(&escape);
        frame();
        require(!settings_open() && !game_pause::is_paused(), "Escape closes the overlay and restores play");
    }
    SDL_PushEvent(&escape);
    frame();
    require(settings_open() && !g_gamepad_hints, "Esc opens the same overlay with keyboard hints");
    SDL_PushEvent(&escape);
    frame();
    // The dummy display is 1040 x 800 at 100% DPI. Click through the actual
    // menu bar and then use the overlay with a pointer, just as a desktop user would.
    point_at(168, 12, true);
    require(g_menu_open.load(), "Click on Video opens its menu");
    point_at(190, 39, true);
    require(settings_open() && g_active == int(Page::Display), "Video settings opens the in-game Video tab");
    point_at(150, 263);
    require(help_title() == "Resolution", "Pointer hover updates the description");
    point_at(420, 120, true);
    require(g_active == int(Page::Audio) && help_title() == "Master volume",
            "Clicking a tab changes the list and description");
    const bool beforeMute = g_settings.muted;
    point_at(126, 274, true);
    require(g_settings.muted != beforeMute && help_title() == "Mute", "Clicking a switch label changes its value");
    point_at(126, 274, true);
    require(g_settings.muted == beforeMute, "Second click restores mute");
    point_at(910, 720, true);
    require(!settings_open() && !game_pause::is_paused(), "Return to game closes the overlay");
    require(SDL_GetWindowFromID(SDL_GetWindowID(g_sdl_window) + 1) == nullptr,
            "Pointer navigation never creates a second window");

    const int prior_quit_requests = quit_requests;
    SDL_Event close{};
    close.type = SDL_WINDOWEVENT;
    close.window.windowID = SDL_GetWindowID(g_sdl_window);
    close.window.event = SDL_WINDOWEVENT_CLOSE;
    SDL_PushEvent(&close);
    frame();
    require(quit_requests == prior_quit_requests + 1, "Main window close uses the Quit action");
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext(g_game_context);
    g_game_context = nullptr;
    g_app = nullptr;
    SDL_DestroyRenderer(game_renderer);
    SDL_DestroyWindow(g_sdl_window);
    std::filesystem::remove(g_settings_path);
    std::cout << "Unified settings overlay, menu shortcuts, controller navigation, editing, persistence and pause passed.\n";
}
