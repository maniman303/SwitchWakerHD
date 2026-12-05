# Guest-mod overrides

Small port-side changes to the vendored code mod (`mods/ZeldaWWHDMods`, a git submodule) that the mod's own
repository does not carry yet. **The submodule is never edited.** `tools/switch/guest_mods.py` copies a bundled
mod to `build/guest-mods/work/<id>-src`, applies every `tools/switch/guest-mod-overrides/<id>/*.patch` there with
`git apply -p1`, and builds that copy; a patch that no longer applies fails the build with a clear message.

Remove a patch when the mod ships the change upstream and the submodule moves to that commit.

## hd-minimap/start-hidden.patch

hd-minimap 0.2.8: adds the **Don't show on start** bool option (default true). The minimap starts hidden after a
game load; the player presses Show / hide (D-pad left on foot by default) to reveal it. The pinned submodule is
hd-minimap 0.2.7 (`eb7d727`), which always starts visible. The patch changes `manifest.json` (the option and the
version) and `src/mod.c` (reads the option in `configure()` and seeds the on-foot and dungeon choices).
