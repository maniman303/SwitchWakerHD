# Earlier parry prompt — research and implementation plan

Status: **implemented** 2026-12-06 (the research below is kept as the design record; §10 lists what
shipped and the one deliberate omission). Written 2026-12-06 (WWHD, USA decomp addresses;
canonical addresses except the `build/gen` EU addresses marked as such, see §2). The feature is a
built-in mod with a 0…1 s slider (step 0.1, default 0.5 s) that makes the parry prompt appear that
much sooner, with the input accepted that much sooner as well. At 0 the game must behave exactly
as before; the mod itself is off by default like every built-in mod.

The short answer:

* the displayed prompt and the parry dispatch both key off the **same** byte,
  `play.mDoStatus = 0x1A` (`dActStts_PARRY_e`; the dispatch additionally checks the enemy's
  window), so there is no separate HUD change to make: moving the byte's window forward moves the
  displayed prompt, the prompt sound and the green sword glow with it;
* the prompt is a *condition on the locked-on enemy's parry fields*, tested in
  `daPy_lk_c::setSpecialBattle` (prompt) and `daPy_lk_c::changeSpecialBattle` (input). For enemies
  that publish a **frame timeline** in `mBtNowFrame`, shifting the two comparisons in those two
  functions is enough (two instruction hooks);
* the other enemies publish only a **boolean** "in the opening" (`mBtNowFrame` is a constant such
  as 5 while open, 100/1000 while closed), so there is no generic "frames until it opens" value for
  the player to shift. For those the window has to be opened earlier **in the enemy** – a short,
  known list of per-family sites (§4.4). Only that gives an earlier prompt *and* earlier input for
  them.

## 1. What the parry actually is in the code

A parry (the Wind Waker "Parry Attack") is offered by a locked-on enemy that is in one of its
parry openings. The enemy publishes the opening through the common `fopEn_enemy_c` fields
(`decomp/wwhd_src/include/f_op/f_op_actor.h:191-232`):

| field | offset | meaning |
|---|---|---|
| `mBtHeight`, `mBtBodyR` | 0x3AC, 0x3B0 | the leap/roll target geometry, used by the parry proc |
| `mBtMaxDis` | 0x3B4 | max horizontal distance for the opening |
| `mBtStartFrame` | 0x3B8 | window start on the enemy's own timeline |
| `mBtEndFrame` | 0x3BC | window end |
| `mBtNowFrame` | 0x3C0 | the enemy's current timeline value **or** an in/out flag (see §3) |
| `mBtAttackType` | 0x3C4 | which parry proc: 1 jump, 2 roll, 3 vertical jump, 4 finisher |

Only the player reads these fields (`grep mBtNowFrame/mBtStartFrame/... wwhd_src`): every writer is
an enemy. So widening/shifting them in the enemy cannot change the attack itself – it only changes
what Link is allowed to parry. That is the key fact for §4.4.

### 1.1 The prompt: `daPy_lk_c::setSpecialBattle` (0x023EC370)

Called from `setDoStatus` (`d_a_player_main_02.cpp:3086`; the call is at `:3135`, before
`setDoStatusBasic`) every frame the player recomputes the action prompt. `setSpecialBattle` sets the
do-status to 0x1A only when all of these hold (`d_a_player_main_02.cpp:2974-3019`):

* the A attention entry is type `fopAc_Attn_TYPE_BATTLE_e` (2) and the locked-on enemy's group is 2;
* Link has the sword equipped, is not guarding, and is not cursed;
* the enemy has `mBtAttackType != 0`;
* `mBtStartFrame - 1.5f <= mBtNowFrame < mBtEndFrame` (the 1.5 is the game's own head start for
  the prompt; HIO folded in HD);
* the horizontal distance to the enemy is below `mBtMaxDis`.

Then it writes `dComIfGp_setDoStatus(0x1A)`. `setDoStatusBasic` only writes lower-priority prompts
while the byte is blank, so 0x1A wins for that frame.

`setSpecialBattle` takes a flag: `setDoStatus` calls it with `0` (the normal prompt path, all
stages), while the sword cut procs call `Link08_setSpecialBattle(self, 1)` every frame
(`d_a_player_main_08.cpp:444, 532, 583, 634, 688, 760`). With `1` the function returns at once
unless the start stage is `GTower` (`d_a_player_main_02.cpp:2976-2981`). So the **in-swing**
prompt/parry (`lk_checkParry` in the cut procs) is the Ganon's Tower special battle, or the
`m34C5 == 5` combo path; outside Ganon's Tower the prompt the player sees comes from the normal
`setDoStatus` path (idle/run), and the cut procs' per-frame `setSpecialBattle(1)` cannot turn it on.
The mod's player-side hook applies to both, but it does not make in-swing parry available where the
game itself does not offer it.

### 1.2 The display: the HD command guide reads the byte

* `hdCommandGuide_c::getButtonCommand(0)` returns `play.mDoStatus` (`d/hd_screen_command_guide_extra.cpp:640-668`).
* `updateCommandButton(0)` special-cases 0x1A (`:494-527`): it hides the word and plays the flashing
  A-button animation instead (frame 14, animation 15).
* The meter plays sound `0x85F` when the status changes to PARRY (`d/d_meter_01.cpp:1409-1439`).
* The sword glows green and vibrates once when the draw code sees `mDoStatus == 0x1A`
  (`d/actor/d_a_player_main_04.cpp:1837-1902`, `m355C` is its 30-frame cooldown).

So the "display layer" is not a second place to patch: making `mDoStatus` 0x1A earlier makes the
prompt, its sound and the glow earlier. No HUD code change is needed.

### 1.3 The input: `daPy_lk_c::changeSpecialBattle` (0x023E5400)

The A press path reaches this function every frame while idle (`checkNextActionFromButton`,
`d_a_player_main_03.cpp:948-1078`) and from the sword procs
(`d_a_player_main_08.cpp:445, 533, 584, 635, 689, 761`; the in-swing path is Ganon's Tower /
the `m34C5 == 5` combo, §1.1). It requires
`mpAttnActorLockOn != nullptr` and (`mDoStatus == 0x1A || m34C5 == 5`), then
(`m34C5 == 5` or (`mItemTrigger & 1` and `!(mBtStartFrame > mBtNowFrame)`)), and finally dispatches
on `mBtAttackType` to `procBtJump_init` / `procBtRoll_init` / `procBtVerticalJump_init` or the
finisher flag (`d_a_player_main_02.cpp:822-845`, `:737-820`).

Note the shapes of the two tests:

* prompt: `start - 1.5 <= now < end`;
* input:  `start <= now`, with the upper end coming from the prompt byte (`now < end`).

The 1.5-frame gap is vanilla. The mod should keep it (§4.3).

## 2. Addresses

Every address in this repository is the **USA** (canonical) address, per `tools/recomp/builds.py`.
`build/gen` on this PC was generated from the EU copy, so the instruction comments in it are EU
addresses (`EU = canonical + 4` in this region; a function name `f_023E5400` is canonical and its
instructions start at EU `0x023E5404`). Use
`python -c "import sys; sys.path.insert(0,'tools/recomp'); import builds; print(hex(builds.by_name('EU').canon_code(0x...)))"`
to go back to canonical before writing a hook file.

## 3. Why there is no one-shot "time shift"

The 1.5-frame lead is why the prompt is a *window*, but the game gives the player no generic signal
of how many frames remain until it opens. The enemies split into two families:

1. **Timeline enemies** use `mBtNowFrame` as a real frame number and set `mBtStartFrame` /
   `mBtEndFrame` per attack. Examples found in the decomp: Bokoblin `bk` (`d_a_bk_fight.cpp:864`),
   Darknut `tn` (`d_a_tn.cpp:1529-1535`), Floormaster `fm` (`d_a_fm.cpp:807-824`), Orca
   `npc_ji1` (`d_a_npc_ji1.cpp:268` / `d_a_npc_ji1_battle.cpp:221`). For these, lowering the
   start side of the two player comparisons shifts the opening earlier exactly.
2. **Boolean enemies** publish `mBtNowFrame = 5` (or 10, or 15) while the opening is on and
   100/1000/0 while it is off. They know the opening from their own attack timer, which is
   **not** in `fopEn_enemy_c`: Moblin `mo2` (`mBtCounter`/`mBtWindow*`), ChuChu `cc`
   (`mAttackFrame` + REG thresholds), Mothula `gm` (`mAttackFrame` + HIO), final Ganondorf
   `fganon` (`mBtAttackTimer`), Ganondorf `gnd` (`mGuardTimer`/`mGuardTimerAlt`), Magtail `mt`
   (`mAttackFrame` + HIO). The player cannot see any of that, so the only way to show their
   prompt earlier is to start their opening earlier in the enemy code.

A player-side "look ahead" is therefore impossible for family 2 without duplicating every
enemy's window logic. The plan below does the two jobs where each is cheap.

### 3.1 Units: counters are 30 Hz, but animation frames are not

The slider is in seconds, so the engine's frame unit has to be known:

* **30 Hz counters/timers** (the whole family 2): Moblin `mBtCounter`, ChuChu `mAttackFrame` (counted
  on the tick30 step, `d_a_cc_exec.cpp:1115-1128`), Mothula and Magtail (their true-60 `Guard` runs
  the attack frame on the tick30 step), final Ganondorf's `mBtAttackTimer` and Ganondorf's
  `mGuardTimer*`. 0.5 s = 15 frames, also in true-60.
* **Animation frames** (the timeline family): the Bokoblin's `mAttackFrame` is explicitly a
  "hand-stepped animation frame" advanced by the step's play speed (`d_a_bk_fight.cpp:16-27`,
  `bk_t60_attack_advance`), and Darknut `tn` (`mBtNowFrame` = body morf frame), Floormaster `fm`
  (`mpMorf->getFrame()`) and Orca (`mBtNowFrame = frame`) use the morf frame directly. There, 15
  frames is 0.5 s **only while the attack animation plays at 1.0 frame/frame**; an attack at 1.2×
  makes the prompt 0.42 s early, one at 0.5× makes it 1 s early.
* The player-side sites (§4.2) see only the float `mBtStartFrame` / `mBtNowFrame`, not the morf
  rate. A precise seconds-to-frames conversion for those enemies needs the locked-on enemy's
  `mDoExt_McaMorf::mFrameCtrl.mRate` (a small per-class morf-offset table, or a rate measured from
  successive `mBtNowFrame` values) and `frames_effective = seconds * 30 * rate`.
* The first milestone can treat `frames` as **animation frames at 1×** for the timeline family
  (still a real early prompt, just approximate in wall time) and be exact for the counter/timer
  family. The rate correction is the difference between "earlier by N frames" and "earlier by N
  seconds" and must be decided before claiming the slider is in seconds for every enemy.

## 4. Proposed implementation

### 4.1 The setting

Built-in mod `parry-window`, "Earlier parry prompt", Gameplay:

* off by default (mod switch), startup env `WWHD_MOD_PARRY_WINDOW`;
* option `WWHD_MOD_PARRY_LEAD` / `mod.parry-window.lead` / profile key `parry-window.lead`;
  0…1 s, step 0.1, default 0.5, `%.1f s` slider (`option_slider` rounds to the format's precision,
  so `%.1f` is the 0.1 step);
* `frames = round(seconds * 30)` for the 30 Hz counter/timer family; the animation-frame family
  uses the same number as animation frames (or applies the rate from §3.1). For the first
  milestone the number is a frame count, and the slider's label is only exactly seconds on the
  counter/timer enemies.

### 4.2 Family 1: lower-bound shift at the two player comparisons (2 hooks)

Canonical instruction sites (both are the `fcmpu`; the recompiler puts the hook before the
instruction and reloads the FP registers afterwards):

| hook | function | instruction | what it holds |
|---|---|---|---|
| `@023EC448` | `setSpecialBattle` | fcmpu, `d_a_player_main_02.cpp:3009` | `f0 = mBtStartFrame - 1.5`, `f12 = mBtNowFrame` |
| `@023E545C` | `changeSpecialBattle` | fcmpu, `d_a_player_main_02.cpp:827` | `f13 = mBtStartFrame`, `f0 = mBtNowFrame` |

Handler sketch (runtime/src/mods/parry_window.cpp):

```cpp
extern "C" void site_023EC448(Cpu* c) {  // start - 1.5
    const float f = mods::parry_lead_frames();
    if (f > 0) { c->f[0].ps0 -= f; c->f[0].ps1 = c->f[0].ps0; }
}
extern "C" void site_023E545C(Cpu* c) {  // start
    const float f = mods::parry_lead_frames();
    if (f > 0) { c->f[13].ps0 -= f; c->f[13].ps1 = c->f[13].ps0; }
}
```

Only the lower bound moves; `mBtEndFrame` is untouched, so the original late part of the window
still works. At 0 the handlers do nothing and everything is vanilla. With 0.5 s (= 15 frames for
the 30 Hz counter/timer family, 15 animation frames for the timeline family at a 1× rate, and
16.5 for the prompt because of the game's 1.5-frame lead):

* prompt: `start - 16.5 <= now < end`;
* input:  `start - 15 <= now` (still gated by the prompt byte).

Coverage: every timeline enemy (Bokoblin, Darknut, Floormaster, Orca). No other code reads these
fields (§1), and `mBtAttackType` gates the whole function, so inactive enemies are unaffected.
The shift is in the enemy's own frame unit; for these enemies it is an animation frame (§3.1), so
15 frames is 0.5 s only at a 1× animation rate unless the rate correction is added.

### 4.3 The 1.5-frame lead

Keep the game's own 1.5-frame head start: the prompt still appears 1.5 frames before the input
accepts. That is vanilla; the player already knows it. If an exact alignment is ever wanted,
shift the input by `frames + 1.5` as well, but then slider 0 would no longer be identical to
vanilla (state this if it is chosen).

### 4.4 Family 2: open the enemy's own window earlier (per family)

The same rule applies to all of them: **start the opening `frames` earlier, keep the original
end**. Widen, do not move the whole window, or a player pressing at the original time would lose
the parry. Because only the player reads these fields, nothing in the enemy's attack changes.

| enemy | code | what to widen |
|---|---|---|
| Moblin `mo2` | `d_a_mo2_exec.cpp:1115-1142`; fields at `mBtCounter` 0x2D4C, window starts/lengths 0x2D4E…0x2D54, timer 0x2D56 | start the timer `frames` before `mBtWindow1Start`/`mBtWindow2Start` and add the same amount to its length (`len + min(frames, start)`, clamped so the counter cannot go below 0). Can be one hook after `mBtCounter++` (does not run into a shortening: the original sets `len` exactly when the counter reaches the start, which is what the countdown has already reached). In `build/gen` (EU) the loads are at 0x021CC2F0/0x021CC300 (window starts) and 0x021CC308/0x021CC31C (lengths); canonical minus 4 in this region (0x021CC2EC, 0x021CC2FC, 0x021CC304, 0x021CC318). Hook *after* a load to change the loaded value, e.g. EU 0x021CC2F4 (canonical 0x021CC2F0) for window 1 |
| ChuChu `cc` | `d_a_cc_exec.cpp:885-906`; `mAttackFrame` 0x40E | it opens when `mAttackFrame > REG_F(8,7)`; lower that first threshold by `frames` (keep `mAttackFrame < REG_F(8,8)+25`) |
| Mothula `gm` | `d_a_gm.cpp:557-565` and `:1990-2001` (both `mBtNowFrame = 5` sites) | `counter > mAttackStartFrame` → lower `mAttackStartFrame` by `frames`; the second site uses `+17` as its end and the same start |
| final Ganondorf `fganon` | `d_a_fganon.cpp:2093-2102`; timer set at `:499` and `:1506` | the window opens when `mBtAttackTimer` is **set** (`frame == mSwingHitFrame`); set it at `mSwingHitFrame - frames` and start it `frames` higher so it still ends at the original frame (extending the initial value alone only moves the *end*, not the start) |
| Ganondorf `gnd` | `d_a_gnd_exec.cpp:914-933`; timer set at `d_a_gnd.cpp:573` | the window opens when the guard reaction sets `mGuardTimer`; extending that value only lengthens the end. A true earlier start needs the reaction point moved (or `mGuardAttackType` set earlier); treat this boss separately and decide whether the earlier opportunity is meaningful before adding a hook |
| Magtail `mt` | `d_a_mt_exec.cpp:607-615` | `mAttackFrame >= mAttackStartFrame` → lower the start by `frames`, end unchanged |

These are instruction hooks as well (or, where a whole per-frame block is easier to express, one
hook after the block that re-sets `mBtNowFrame = 5`/`mBtAttackType` for the early range). The
exact site addresses must be read from `build/gen` and converted to canonical (§2); the decomp
line references above are the search anchors. The same `frames` value comes from the mod.

These handlers read and write **guest memory** (the enemy's `be<>` fields) through the port's
`ldf32`/`stf32`/`ld16`/`st16` with the HD offsets in the decomp headers; the actor pointer comes
from the hooked function's register and must be range-checked before use. The player-side sites
(§4.2) need no guest reads.

Moblin example: attack 1 opens its windows at counter 8 for 12 frames and at 34 for 25 frames
(HIO defaults). With 0.5 s (15 frames) they open at 0 for `12 + 8 = 20` frames and at 19 for
`25 + 15 = 40` frames, so both still close at the original counters 19 and 58 – earlier start,
same end.

If the first version should be smaller, ship §4.2 only (Bokoblin and Darknut, the common melee
enemies; the Moblin is the most visible gap) and add the families in §4.4 one at a time with a
test each.

### 4.5 Why not a whole-function hook

`hook_023EC370` / `hook_023E5400` (replace the functions) would work but means reimplementing the
full attention/enemy checks and staying in sync with the decomp; two instruction sites change two
comparisons and nothing else. `f_..._orig` exists, but the smaller hook is preferred for the
shipped build and the decomp build (a function with an instruction site stays recompiled in the
decomp build, as with Relaxed pick ups; the decomp submodule is not touched).

## 5. Files this will touch

* `runtime/src/mods/parry_window.cpp` / `.h` (new): the setting (`std::atomic<float>` or int
  frames), the two (and later more) `site_*` handlers, `WWHD_PARRY_LOG=1` diagnostics.
* `runtime/src/mods/mods.h`: `bool parry_window(); void set_parry_window(bool); float parry_lead(); void set_parry_lead(float);`
* `runtime/src/mods/manager.cpp`: `Entry` in `catalogue` and a `number("mod.parry-window.lead",
  "WWHD_MOD_PARRY_LEAD", 0.f, 1.f, set_parry_lead)` in `load_saved`.
* `runtime/src/overlay/overlay.cpp`: `option_slider(menu_i18n::tr("Earlier by"), mods::parry_lead(),
  0.f, 1.f, "%.1f s", mods::set_parry_lead, save)` for mod id `parry-window`; save via
  `hostui::set("mod.parry-window.lead", ...)` and `packages::remember_option("parry-window.lead", ...)`.
* `runtime/src/mods/packages.cpp`: `save_parry_window_options` / `load_parry_window_options` in
  the `defaults`, `create_profile`, `select_profile` lists next to the relaxed-pick ones.
* `tools/recomp/hooks_parry_window.txt` (new; `hook_files()` globs `hooks_*.txt`): the sites from
  §4.2 (and later §4.4). Editing it needs the game code translated again (`recomp.py`); it is a
  normal build hook, so the `build/gen` of the normal and the decomp build both keep the function
  recompiled and take the handler.
* New runtime `.cpp` is picked up by `file(GLOB_RECURSE RUNTIME_SOURCES ... runtime/src/mods/*.cpp)`.
* `runtime/tools/mod_manager_test.cpp`: `entries().size()==29` becomes 30, the comment listing the
  mods gains this one, stubs for `mods::parry_window` / `mods::set_parry_window` (and the option
  functions the manager calls) must be added, and there should be an option round-trip test
  (`mod.parry-window.lead` saved/loaded/clamped) and `env("WWHD_MOD_PARRY_LEAD", nullptr)`.
* CMake test targets that compile `manager.cpp` from an explicit source list, not the runtime glob:
  `mod_manager_test` (line 573), `mod_package_test` (581), `mod_oneclick_flow_test` (2993-2997) and
  `mod_experimental_test` (3008) must also list `runtime/src/mods/parry_window.cpp`, or they fail to
  link once the catalogue references it.
* `runtime/src/menu_i18n_mods.inc` (six languages): the mod name, description, option label, help
  and the `WWHD_MOD_PARRY_LEAD=...` note; run `runtime/tools/menu_i18n_check.py` afterwards.
* User-facing lists: `README.md` (the built-in mods table), `docs/mod-manager.md` and
  `docs/settings-page.md`; a `CHANGELOG.md` entry at release.
* Randomizer compatibility: `compat_hook_files()` includes every `hooks_*.txt`, so the new file
  changes the randomizer profiles' `hooks_sha256`. Regenerate/check `tools/recomp/randomizer-*.json`
  (`mk_randomizer_profile.py` / `randomizer_compat.py`) and the decomp build's
  `decomp_hooks.txt`/configure digest. Do not ignore this: the randomizer compatibility tests
  compare the exact hook words.

Fresh-install defaults: the mod is off, the option is 0.5 (applied only while the mod is on), no
`[dev]` entry, no new player-visible default.

## 6. Verification plan

* No console work now (not permitted for this task).
* Host/CI: `mod_manager_test` (the new catalogue size, stubs, option round trip), `mod_package_test`,
  `mod_oneclick_flow_test`, `mod_experimental_test`; `runtime/tools/menu_i18n_check.py`; the
  randomizer compatibility check after the new hook file; the normal and decomp recompiler runs
  (the new sites must be accepted and the decomp build must keep those functions recompiled).
* Unit: the seconds→frames rounding (0.1→3, 0.5→15, 1.0→30) and the 0…1 clamp; handler does
  nothing when off or 0. For the animation-frame enemies, also test the rate correction if it is
  implemented (1.2× → 18 frames at 0.5 s).
* In game, per family: lock on to the enemy, watch the flash/glow/sound, then press A
  intentionally at the earliest flash and confirm the parry proc (`daPyProc_BT_JUMP_e`,
  `daPyProc_BT_ROLL_e` or `daPyProc_BT_VERTICAL_JUMP_e`): add `WWHD_PARRY_LOG=1` to log `enemy`,
  `mBtAttackType`, `start/end/now`, the applied `frames` and the resulting DoStatus/parry proc on
  every change. `dComIfGp` + 0x5BB7 can also be watched with the existing `WWHD_PLAYCTX_LOG=1`
  (`[playctx] A=..`).
* A/B with the slider at 0 and the mod off must be identical (no log line, no change).
* Check the late side still works: with 0.5 s on, a press at the original (unmodified) late part of
  the window must still parry. For family 2 this is the "keep the end" check.
* Check enemy behaviour is unchanged: the attack animation, the damage it deals, and the enemy's
  own damage reactions must be identical (only `mBtNowFrame`/window fields change; §1).
* true-60/120/240 fps: for the 30 Hz counter/timer family the 0.5 s must be 0.5 real seconds, not
  0.25. For the animation-frame family the 15-frame shift is tied to the animation rate (§3.1), so
  measure the same animation at both rates instead of assuming a fixed wall time.
* Test in the two input contexts separately: the normal idle/run path (`checkNextAction`) and the
  Ganon's Tower in-swing special battle. Outside Ganon's Tower, a mid-swing press is not expected
  to parry; do not treat that as a mod failure (the game does not set the prompt there, §1.1).
* Test the distance gate: with the enemy farther than `mBtMaxDis` at the earlier time (a lunge or
  jump attack), the prompt may not appear until it is in range; the 0.5 s is a maximum, not a
  guarantee.
* Bosses (Ganondorf, final Ganondorf, Mothula, Magtail) after their families are added; Orca's
  tutorial; a Darknut and a Bokoblin for the player-side hooks.

## 7. Open points / risks

1. **Family-2 coverage is per enemy.** The family table in §4.4 is the list of boolean-window
   writers found in the decomp (`grep mBtNowFrame`; the remaining writers are the timeline families
   or their "window off" resets), but a stage actor outside it may publish a window some other way.
   The mod should default to doing nothing for unknown enemies.
2. **Clamping at the start of an attack.** If `start - frames < 0`, the opening starts at the
   first frame of the attack (Moblin window 1) – that is the earliest possible and should be
   clamped, not wrapped. The window length must then grow by `start`, not by `frames`, or the end
   would move later.
3. **Overlapping Moblin windows.** If window 2's earlier start falls inside window 1, opening it
   must not shorten window 1. Prefer `timer = max(timer, new length)` and keep the original
   assignment at the real start.
4. **The 1.5-frame lead** (§4.3) is kept; if the player presses on the very first prompt frame the
   press is 1.5 frames early (vanilla behaviour). Aligning them is a one-line change to the input
   site but makes slider 0 differ from vanilla.
5. **Random windows.** ChuChu/`cc` and `gnd` use random values around their timers; a widened
   opening is still random in the same way, only earlier.
6. **Save states** store the enemy fields; a state taken while a window is artificially open has a
   larger `mBtWindowTimer`, which expires normally. No persistent state in the mod itself, so
   switching it off returns to the enemy's own timing on the next window.
7. **Countdown timers vs. comparison windows.** The comparison families (Moblin, ChuChu, Mothula,
   Magtail) can be opened earlier by moving the lower bound. The countdown-timer families need the
   **set** point moved (final Ganondorf's `mSwingHitFrame`); extending a timer that is already
   running only lengthens the end. Ganondorf's `gnd` opening starts at the guard reaction, so an
   earlier start changes how that boss offers the counter and must be judged in play.
8. **Decomp build:** the hooked functions stay recompiled (they contain instruction sites), the
   behaviour is the same in both builds, and `decomp/` is not touched.
9. **HUD/guide latency and gates.** (the guide's word/animation is drawn from the byte after Link's step, one
   step of display latency, `docs/prompt-action-mismatch.md` §3) applies to the earlier prompt
   too; the mod does not (and cannot) make the icon show before the byte. The guide's
   `isCommandAReady` still hides it during events and while `mPlayerStatus[0][0] & 0x11`, and
   `updateCommandButton` can hold a button frame (`mButtonFrames[0] == 5`), so the visible prompt
   can lag the byte by a step or more.
10. **What an early parry does.** The parry proc starts where it is pressed; the enemy's attack
    animation is not slowed. Pressing 0.5 s before the original opening runs `procBtJump` /
    `procBtRoll` / `procBtVerticalJump` earlier, so the counter can resolve before the enemy's
    active frames. That is the requested behaviour (a wider opportunity, not a slower enemy); if a
    family turns out to be useless this early, the alternative is to freeze or slow the enemy's
    attack for the pre-roll, which is out of scope here.
11. **Seconds vs. animation frames for the timeline family** (§3.1). The player-side shift is 15
    *animation* frames for the Bokoblin/Darknut/Floormaster/Orca; 15 frames is only 0.5 s at a 1×
    animation rate. Either accept the approximation for the first version or add the per-enemy
    rate correction; do not claim exact seconds on those enemies without it.
12. **The distance gate at the earlier time.** Both the prompt and the input still require the
    enemy within `mBtMaxDis` at the earlier moment. A jumping/lunging enemy may be farther away
    when the widened window opens, so the prompt can appear later than the requested 0.5 s (or not
    until the enemy closes in). This is a real limit of shifting only the time, not the reach; the
    mod should not be advertised as a guaranteed 0.5 s on every attack.
13. **Process order.** The player can run before the enemy in the frame (the decomp notes this for
    the ChuChu and the Moblin's true-60 counter), so Link may read the previous frame's window;
    that adds up to one 30 Hz frame of latency to both the earlier prompt and the input. The timing
    is still relative to the enemy's window, but the exact wall-clock offset is off by that step.

## 8. Summary of the exact mechanism

```
enemy execute  ── writes mBtAttackType / mBtStartFrame / mBtEndFrame / mBtNowFrame
Link execute
  setDoStatus (0x023EC498)
    setSpecialBattle (0x023EC370)         start-1.5 <= now < end  ──> play.mDoStatus = 0x1A
  A press:
    checkNextActionFromButton / cut procs
      changeSpecialBattle (0x023E5400)    A & start <= now        ──> procBtJump/Roll/Vertical
HUD (draw pass)
  hdCommandGuide getButtonCommand/updateCommandButton (0x0264A774 / 0x02649E08)
    mDoStatus 0x1A ──> flashing A animation, no word
  dMeter_Execute (0x02593B10) ──> sound 0x85F on the change
  daPy_lk_c sword glow ──> green glow + one vibration while mDoStatus == 0x1A
```

The mod moves the two `<=` lower bounds (family 1) and the enemy window starts (family 2); the
byte, the guide, the sound and the glow then all follow on their own.

## 9. Review addendum: gaps found after the first draft

Checked against the decomp on 2026-12-06. The body above has been corrected; the list is kept so
the remaining decisions are explicit.

1. **The timeline family is not a 30 Hz timeline.** The first draft said every parry timer counts
   30 Hz frames. The Bokoblin's `mAttackFrame` is a hand-stepped **animation** frame
   (`d_a_bk_fight.cpp:16-27`), and Darknut `tn`, Floormaster `fm` and Orca use their morf frames.
   The slider's seconds are exact only for the 30 Hz counter/timer family; §3.1 now states the
   rate problem and the two options (accept animation frames, or correct by `mFrameCtrl.mRate`).
   This is the main design decision still open.
2. **`setSpecialBattle(1)` is Ganon's Tower only.** The cut procs call the function with `1`, and
   that path returns outside `GTower`; the in-swing parry is the special battle (or the `m34C5 == 5`
   combo). The first draft mentioned the cut procs without this caveat, which would mislead the
   test plan; §1.1 now says it.
3. **Host tests and CMake source lists.** `mod_manager_test.cpp` hardcodes `entries().size()==29`
   and stubs every catalogue entry, so the new mod fails the test/link unless it is updated
   (size 30, stubs, option round trip). Four test executables list `manager.cpp` explicitly and do
   not use the runtime glob; they need the new `.cpp`. §5 lists them.
4. **The UI strings are translated.** The mod name and description go through `tr(...)`, and the
   option help is a `menu_i18n` row; the six translations in `runtime/src/menu_i18n_mods.inc` and
   `menu_i18n_check.py` are missing from the first draft. The README/docs built-in-mod lists are
   also missing. §5 now lists both.
5. **The randomizer compatibility profile commits to the hook digest.** `compat_hook_files()`
   includes every `hooks_*.txt`, so a new file changes `hooks_sha256`; the profiles must be
   regenerated/checked. The decomp build's `decomp_hooks.txt`/configure digest also needs a
   regenerate. §5 lists this.
6. **Distance gating at the earlier moment.** The early prompt/input still require the enemy within
   `mBtMaxDis`; a lunge/jump can make the early window open while the enemy is out of reach, so
   0.5 s is a maximum, not a guarantee. Added to the risks and test plan.
7. **Process order and guide gates.** The player can read the previous frame's window (ChuChu /
   Moblin process order), and the guide has its own `isCommandAReady`/`mButtonFrames` gates; the
   visible prompt can lag the byte. Added to the risks.
8. **Countdown-timer set points.** Extending a running timer (`fganon`, `gnd`) only moves the end;
   the start moves only when the **set** point moves. The first draft's "add frames to the timer"
   was wrong; §4.4 now distinguishes comparison windows from countdown timers and flags `gnd`'s
   guard reaction as a separate decision.
9. **Guest-memory access in the enemy-side hooks.** The B-type handlers read/write `be<>` fields
   through the port's `ldf32`/`stf32`/`ld16`/`st16` and must range-check the actor pointer; the
   first draft only described the decomp fields. §4.4 now says it.

## 10. Implementation status (2026-12-06)

Shipped as a built-in mod:

* `runtime/src/mods/parry_window.cpp` — the mod switch and lead, the two player comparisons and
  the enemy-side window starts. The timeline lead is measured from successive `mBtNowFrame` values
  (the Bokoblin's hand-stepped animation frame and the Darknut/Floormaster/Orca morf frame), so the
  slider is in seconds, not a fixed frame count.
* `tools/recomp/hooks_parry_window.txt` — `@023EC448` and `@023E545C` (timeline), `@021CC378` /
  `@021CC3E0` (Moblin), `@0210F014` (ChuChu), `@0214F068` / `@0214F0C4` (Mothula), `@021DAC84`
  (Magtail), `@02139590` / `@0213CDF4` (final Ganondorf).
* `mods/manager.cpp`, `mods/mods.h`, `overlay/overlay.cpp`, `mods/packages.cpp`: the catalogue
  entry, the 0…1 s slider (`WWHD_MOD_PARRY_LEAD`, default 0.5), profile/host persistence.
* `menu_i18n_mods.inc` for the option label, help and environment note; README, settings page,
  mod-manager page, and the host-test stubs/count/round-trip.

**Deliberately not covered:** Ganondorf (`gnd`). Its opening starts when a guard reaction sets
`mGuardTimer`; extending that timer only moves the end, and moving the reaction earlier would make
the game offer a counter the enemy did not choose. The switch leaves him vanilla. Every other
window family found in the decomp is covered. The mod is off at a fresh install and the original
timing is exactly what runs with the switch off or the slider at 0.

The NRO built for the test is `build/switch-dk/wwhd.nro` (recompiled `build/gen` with the new hook
file).

