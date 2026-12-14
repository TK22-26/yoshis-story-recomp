// In-game menu and controller-accessible settings.

#pragma once

union SDL_Event;
namespace RT64 { struct Application; }

namespace overlay {

// Install our RT64::Inspector on the application's PresentQueue. Must be
// called once after RT64::Application::setup() returns Success.
void attach(RT64::Application& app);

// Remove the Inspector before the application tears down.
void detach(RT64::Application& app);

// Drive the Inspector's ImGui frame. Must be called on the thread that
// owns updateScreen(), immediately after it returns, every frame.
void draw(RT64::Application& app);

// Returns true if the event was consumed and should not reach the game.
// F1 shows or hides the menu. Esc, Back or Start + Back open settings.
bool handle_event(SDL_Event* event);

// Run queued actions on the SDL thread, outside the inspector lock.
void process_actions();
void toggle();
bool is_visible();

} // namespace overlay
