# Driving Eden for port test runs

Eden (the yuzu fork) runs the Switch NRO on the PC. It is the way to reproduce the port's own
measurements - camera motion, flip pacing, shader counts - without the console. Getting input into it
is the hard part: the game only sees a key when the *emulator* window has keyboard focus, and any
mouse click is a touch in the game.

This page is the recipe that works (verified on the Windows test machine, Nov 2026).

## The two windows

| window | what it is | takes the game's input |
| --- | --- | --- |
| console window | Eden's Qt main window (`Eden \| ... \| Wind Waker HD (64-bit) \| Nvidia`) | no |
| emulator window | the largest **visible child** of the console window (the picture, ~1280x675) | yes |

Focusing the console window alone is not enough - keys then go nowhere. The emulator child window is
the one to give focus to.

## Focusing: keyboard focus only

Two steps, no mouse:

1. **Bring the console window forward.** Windows refuses `SetForegroundWindow` from a background
   process, so clear the foreground lock first: attach to the target thread *and* to the current
   foreground thread, tap ALT, then `BringWindowToTop`, `SetForegroundWindow`, `SetActiveWindow`,
   `SetFocus`; a minimize/restore (`ShowWindow(hwnd, 6)` then `9`) is the fallback when the first
   attempt loses to another window.
2. **Give the emulator window keyboard focus.** It belongs to another thread, so
   `AttachThreadInput(GetCurrentThreadId(), emulatorThread, true)`, `SetFocus(emulator)`, then detach.

Verify before sending anything:

- `GetForegroundWindow() == console window`
- `GetGUIThreadInfo(emulatorThread).hwndFocus == emulator window`

If either is false the key would go to another window; `SendInput` is global injection, not a message
to a window.

## Never click the picture

**Do not use `mouse_event`, `SetCursorPos` or any synthetic click in the input path.** The picture is
a touch surface in the emulator (mouse -> emulated touch) and in the game (GamePad touch panel). A
"focus click" is therefore a tap in the game: it changes state (menus advance, the file select jumps,
a new-game dialog appears) and silently breaks the run. This was the bug in several earlier scripts.

Keyboard focus alone is what makes keys work; a click is not part of it.

## Sending a key

`SendInput` with one `INPUT` of `type = INPUT_KEYBOARD`:

- `wVk` = the virtual key, `wScan` = the scan code, `dwFlags = 0` for key down;
- second call with `dwFlags = KEYEVENTF_KEYUP` for key up;
- hold ~170 ms between them (shorter presses are sometimes missed by the game's menus).

Do not use `keybd_event` for the game's keys (legacy, and it is only used here for the ALT tap),
`PostMessage(WM_KEYDOWN)` (never reaches the Qt render widget) or `SendKeys` (sends character events,
not key events).

The C# `INPUT`/`KEYBDINPUT` structs must match Win32 (with padding to the union's `MOUSEINPUT`
size), otherwise `SendInput` fails silently.

## Which console button a key is

Eden maps keys in `config/sdl2-config.ini`, per player, as `engine:keyboard,code:<SDL scancode>`:

```ini
player_0_button_a="engine:keyboard,code:4,toggle:0"    # A key
player_0_button_b="engine:keyboard,code:22,toggle:0"   # S key
player_0_button_x="engine:keyboard,code:29,toggle:0"   # Z key
player_0_button_y="engine:keyboard,code:27,toggle:0"   # X key
player_0_button_l="engine:keyboard,code:9,toggle:0"    # F key
player_0_button_r="engine:keyboard,code:11,toggle:0"   # H key
player_0_button_zl="engine:keyboard,code:20,toggle:0"  # Q key
player_0_button_zr="engine:keyboard,code:26,toggle:0"  # W key
player_0_button_plus="engine:keyboard,code:16,toggle:0"   # M key
player_0_button_minus="engine:keyboard,code:45,toggle:0"  # - key (unusable, see below)
```

On the tested configuration **keyboard X confirms menus, i.e. it presses console A**. Do not assume the
rest from the table - press the key at the title screen and watch what the game does (or which console
button the port reports) before relying on it on another machine.

Eden's own shortcuts take keys before the game: `-` is Eden's "volume down", so console Minus cannot
be reached with the `-` key at all.

## The run recipe

1. Close any running Eden - only one instance, otherwise there are two candidate windows.
2. Write the settings (see below).
3. Start `eden.exe -g <path>\wwhd.nro` with the working directory
   `%APPDATA%\eden\sdmc\switch\wwhd` (the NRO's `sdmc:/switch/wwhd`).
4. Wait for the **emulator window** to appear (it shows up while the game boots; up to ~90 s).
5. Wait 25 s more: the port loads, then plays a ~40 s intro; the title/file select must actually be up
   before keys mean anything.
6. Then: keyboard X, 5 s, keyboard X, 3 s, keyboard X, 6 s.
   - 1st: title -> file select
   - 2nd: Quest Log 1 -> its panel (Return / Erase / Copy / Start)
   - 3rd: Start -> the Quest Log loads
7. The game is now in gameplay; camera, buttons and sticks all work through the same path.

Leave Eden running afterwards: closing it discards the loaded save state and any measurement in
progress.

## Settings: `settings.ini [dev]`, not the environment

The Switch build does not see the host environment. At start it reads `[dev]` from
`sdmc:/switch/wwhd/settings.ini` and `setenv()`s every `KEY=VALUE` (`main_switch.cpp`,
`read_at_start`), and logs each as `[settings] [dev] ...`.

Useful entries for measurements:

```ini
[dev]
WWHD_SAVE_DIR=save-lighthouse
WWHD_MODS_TRACE=camera_eden.txt
WWHD_LOG_FLIP_PACING=1
WWHD_LOG_VSYNC=1
WWHD_INTERP=0
```

The trace file is opened with the path as given, relative to the **guest's working directory**, which
is `sdmc:/` - so it lands in `%APPDATA%\eden\sdmc\camera_eden.txt`, *not* in the game folder.

`WWHD_PORTABLE_LOAD=states/<state>.wwstate` is a stale test leftover to watch for: it drops the run
into whatever room the state was taken in (the lighthouse, where the camera is clamped and left/pitch
barely move). Remove that line to continue the Quest Log normally.

## Oracles (read the log, not the screen)

The port writes a session log to `sdmc:/switch/wwhd/logs/wwhd_<date>_<time>.log` (the newest 10 are
kept) and it is the reliable way to tell where a run is:

| line | meaning |
| --- | --- |
| `[screen] file select: the GamePad taken as chosen` | the file select is up |
| `[screen] TV play asked for in GamePad mode: Off-TV Play instead` | a Quest Log was started |
| `[savestate] Portable state: portable state applied` | a portable state was loaded |
| `[savestate] portable load: arrived ...` | the restored room is live |
| `[gx2 flips] 30.0 flips/s, interval p50 33.33 ...` | flip pacing (needs `WWHD_LOG_FLIP_PACING`) |

The camera trace (`WWHD_MODS_TRACE`) prints one line per logic step, e.g.
`1689 camera mode=manual U=... dU=1334 V=0 ...`; measure a stick hold by the `dU`/`V` deltas.

## Measuring camera smoothness

Advance to gameplay (above), then hold the right stick for a few seconds each way - keyboard `L`
right, `J` left, `I` up, `K` down, with a pause between the holds - and read the trace. `dU` is the
yaw delta per logic step; `V` is the **absolute** pitch, so the pitch delta is the difference of two
consecutive `V` values (an s16 angle: a wrap is not a move).

For every hold, check:

| what | good |
| --- | --- |
| plateau mean / sd | sd well under 1 % of the mean |
| ease-in ramp | rises monotonically over a few steps, no overshoot |
| ease-out after release | falls monotonically to 0, no overshoot, no rebound |
| step gaps inside the hold | 0 (no skipped logic steps) |
| zero-delta holes inside the hold | 0 (no dropped camera update) |

Baseline measured in Eden (Nov 2026, Outset, 30 fps, full stick deflection):

- yaw: plateau 1335.3 units/step, sd 2.3 (0.17 %), 10-step ease-in, 6-step release to 0, gaps 0,
  holes 0 (the dither between 1334/1335/1336 is the rounding of 1335.4, not judder);
- pitch: plateau 455 units/step, sd 1.5 (0.33 %), 2-step ease-in;
- flips: p50 33.33, p95 33.34, p99 33.35, max ~33.4 ms - two vblanks per frame. The 0.3-3 % of
  frames over 34 ms that show up in Eden windows are the emulator's own stalls (the loading windows
  show p99 in the hundreds of ms), not the port.

So a 30 fps camera on a 60 Hz panel is shown 2:2: the same picture twice. That repetition is the
30 fps itself, not a pacing defect - it does not go away by changing the swap interval, only by
interpolation (`WWHD_INTERP` / the 60 fps modes).

## Frametime spikes during a long camera sweep (measured Nov 2026, Eden)

Long holds (20 s each way) that turn the camera across the dense part of Outset:

- guest work per frame: **11 000 -> 27 500 GX2 commands** (draws stay ~5 200; register writes
  13 700 -> 20 600);
- `render thread busy 972-980 ms/s` of a 1000 ms second, i.e. ~32 ms of the 33.3 ms budget - **no
  headroom**;
- flips: p95 36-48 ms, and in the worst window 235 of 300 frames over 34 ms; the logged hitches are
  55-95 ms with `render` and `draws` dominating and **`shaders 0.0 ms (0 DKSH loads)`, `uploads 0`,
  `0 stream full`, `0 frames over the 4 MiB command slice`**.

So the spike is not shader, upload or stream-ring streaming: it is per-draw CPU on the render thread
reaching the frame budget. Per draw the port spends (host numbers, x86): total 5.5 us = lookup 0.4 +
indices 0.6-1.1 + resources 2.5-2.8 (targets 0.47, uniform blocks 0.39, textures 0.53, **ufBlock
1.00**) + state 1.1 + submit 0.1. The index path already has NEON specialisations for the console, so
the host overstates `indices`.

With `WWHD_LOG_HITCH_MS=34` (every three-vblank frame) the breakdown is unambiguous - 568 of 568 slow
frames in gameplay were **draw-bound** (`shaders 0.0 ms`, `uploads 0`, clears/submits ~0), p50 35 ms,
p90 40 ms, at **6 700-7 250 draws** a frame and 33-39 ms of draw time. The draw count itself rises
with the view (the file select is ~1 000, a wide Outset view ~5 200, the sweep's dense view ~7 200).

Verdict: a camera turn across the dense view raises the draw count, the render thread is already at
its budget (~3 us of CPU per draw over 7 000 draws is 21+ ms before anything else), and frames slip to
three vblanks (35-50 ms). The lever is per-draw CPU (ufBlock packing ~7 ms/frame at that draw count,
target/texture lookups, state), not streaming - and it is a console measurement that decides whether a
change is a win.

## Pitfalls

- **Stale PowerShell type.** `Add-Type` is skipped when the type name already exists, so a session that
  loaded an older helper keeps using it (`Method invocation failed because [X] does not contain a
  method named ...`). Give the C# class a versioned name (`EdenWin2`) or use a fresh session.
- **Clicking.** See above: it is a touch, and it is what used to break the runs.
- **One instance.** Two Edens make `Get-EdenWindow` ambiguous.
- **Cold boot only.** The window layout, the intro timing and the focus target are all as described
  for a fresh launch; attaching to an already running game is fine for input, but do not expect the
  first key to land while a menu transition is running.

## Appendix: the three pieces of code that matter

`Add-Type` with a versioned class name (the guard makes it safe to run the script twice in a session):

```csharp
// bring the window forward: the ALT tap clears Windows' foreground lock
public static bool HardFocus(IntPtr hwnd) {
    uint pid, tpid;
    uint target = GetWindowThreadProcessId(hwnd, out pid);
    IntPtr fg = GetForegroundWindow();
    uint fgThread = fg == IntPtr.Zero ? 0 : GetWindowThreadProcessId(fg, out tpid);
    uint self = GetCurrentThreadId();
    bool aTarget = target != self && AttachThreadInput(self, target, true);
    bool aFg = fgThread != 0 && fgThread != self && fgThread != target && AttachThreadInput(self, fgThread, true);
    try {
        keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero);  // ALT down/up
        BringWindowToTop(hwnd); SetForegroundWindow(hwnd); SetActiveWindow(hwnd); SetFocus(hwnd);
        if (GetForegroundWindow() != hwnd) {            // fallback: minimize/restore
            ShowWindow(hwnd, 6); System.Threading.Thread.Sleep(150); ShowWindow(hwnd, 9);
            BringWindowToTop(hwnd); SetForegroundWindow(hwnd);
        }
        return GetForegroundWindow() == hwnd;
    } finally {
        if (aTarget) AttachThreadInput(self, target, false);
        if (aFg) AttachThreadInput(self, fgThread, false);
    }
}

// keyboard focus for the emulator window (another thread): attach, SetFocus, detach
public static bool FocusChild(IntPtr hwnd) {
    uint pid;
    uint target = GetWindowThreadProcessId(hwnd, out pid);
    uint self = GetCurrentThreadId();
    bool attached = target != self && AttachThreadInput(self, target, true);
    try { SetFocus(hwnd); } finally { if (attached) AttachThreadInput(self, target, false); }
    return HasKeyboardFocus(hwnd);
}

// one key event: wVk + wScan, dwFlags 0 for down, KEYEVENTF_KEYUP (2) for up
public static void Key(ushort vk, ushort scan, bool up) {
    INPUT[] a = new INPUT[1];
    a[0].type = 1;                     // INPUT_KEYBOARD
    a[0].u.ki.wVk = vk;
    a[0].u.ki.wScan = scan;
    a[0].u.ki.dwFlags = up ? 2u : 0u;
    SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
}
```

`HasKeyboardFocus` reads `GetGUIThreadInfo(threadOf(hwnd))` and compares `hwndFocus` with the window.

PowerShell around it, per press:

```powershell
$top = largest visible top-level window of the "eden" process
$emu = largest visible child window of $top
HardFocus($top); FocusChild($emu)          # verify: GetForegroundWindow()==$top, HasKeyboardFocus($emu)
Key(0x58, 0x2D, $false); sleep 170ms; Key(0x58, 0x2D, $true)   # keyboard X = console A
```

No mouse call appears anywhere in that path.
