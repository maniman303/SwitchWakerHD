#pragma once
#include <functional>
#include <string>

namespace text_entry {
struct Request;  // overlay/text_entry.h: the game's text prompt (initial text, guide text, mode, language)
}

namespace input {
// Main thread (Switch host loop): read the controllers, show a pending software keyboard.
void update();
void stop_rumble();  // the motors still (the host loop ends)

// The console's firmware keyboard (swkbd) for a text prompt, with the game's own request: its guide text
// shown in the empty field, the keyboard its mode needs (a number pad, a Nintendo Network ID's letters)
// and, where the firmware keyboard has the choice, the game's language's keys. Any thread; the keyboard
// shows on the host loop (update()). The shared input::prompt_text (input.h) is the same keyboard for a
// prompt with no such request (the settings menu's own text fields).
void prompt_text(const text_entry::Request& request, std::function<void(bool ok, std::u16string text)> done);
}  // namespace input
