// SwitchWakerHD (this fork, issue #121): faster parts of game_layouts.cpp (upstream's) for the Switch's main thread,
// kept here so upstream's file changes only by a few marked calls. Timed on the console (EU, stock clocks): reading
// the whole 12 MB 2D pack at the first use took 2313 ms (now its index: 1.3 ms); showing a map again re-decoded it
// (now kept: 0.2 ms). docs/guest-mods-switch-plan.md.
// Every function is called under game_layouts.cpp's lock.
#pragma once
#include <cstdint>
#include <string>

#include "game_layouts.h"

namespace game_layouts::fork {
// a member of the 2D pack (a SARC) at pack_path: the pack's index is read once (its header and tables), then the
// member from the file. False with a short reason.
bool pack_member(const std::string& pack_path, const std::string& name, Bytes& out, std::string& error);
// The mod-requested smoothed picture (docs/pixel-art-upscaling.md): a NoHalo upscale to at least 500 px on the
// long side, then GIMP's median blur (circle radius 6, percentile 50, alpha 50), then a Lanczos-3 reduction to
// the size the HUD draws it at (overlay::hud_scale). The upscaler is not a mod option: the port owns it.
Image upscale_smoothed(const Image& image);
// the finished pictures texture() made, by their "<Layout>/<texture>[#<material>]" key (at most 4 MiB, most
// recently used kept)
bool cached(const std::string& key, Image& out);
void remember(const std::string& key, const Image& image);
// another pack (note_open): the index and the pictures are dropped
void clear();
}  // namespace game_layouts::fork
