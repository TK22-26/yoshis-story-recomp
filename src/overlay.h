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

#ifndef _WIN32
// Linux builds the inspector frame after updateScreen(). On Windows the
// SDL thread draws the menu bar and settings from process_actions().
void draw(RT64::Application& app);
#endif

// Returns true if the event was consumed and should not reach the game.
// F1 shows or hides the menu. Esc, Back or Start + Back open settings.
bool handle_event(SDL_Event* event);

// Run queued actions on the SDL thread, outside the inspector lock.
void process_actions();
void toggle();
bool is_visible();

} // namespace overlay
