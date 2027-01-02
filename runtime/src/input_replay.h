// Input recording and replay for reproducing a bug: a portable state (time of day, Link's place)
// plus every controller read the game used, recorded from crashrec::read and fed back in order.
// Storage: <config>/replays/NAME.wwstate, NAME.input, NAME.info. Debug server command: replay.
#pragma once
#include <string>

#include "input.h"

namespace input_replay {

std::string replays_dir();
bool valid_name(const std::string& name);
std::string state_path(const std::string& name);
std::string input_path(const std::string& name);
std::string info_path(const std::string& name);

// Called from the portable-state save callback (game thread) after NAME.wwstate is written.
bool start_recording(const std::string& name, const std::string& state_path, std::string& why);
std::string stop_recording();
bool recording();

// Loads NAME.wwstate and replays NAME.input after the portable load arrives. Any thread.
bool arm_replay(const std::string& name, std::string& why);
void cancel_replay();
bool replay_busy();
bool wait_replay(int timeout_ms);  // true when the armed replay finished (not failed)

// Controller read path (crashrec::read, game thread).
bool consume_read(int pad, input::PadState& out);  // true: `out` replaces the live read
void record_read(int pad, const input::PadState& p);

std::string status_text();

}  // namespace input_replay
