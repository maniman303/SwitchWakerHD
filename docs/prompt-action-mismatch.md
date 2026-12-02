# The action prompt shows "Pick Up", A does "Roll" — the vanilla prompt/input mismatch

Status: analysis only, nothing changed. Written 2026-12-01 (WWHD, USA/EU, port build of the
decompiled code; addresses below are USA `cking.rpx`).

## 1. Summary

The prompt the player reads and the action A performs cannot disagree inside one logic frame: both are
the **same byte**, `dComIfGp:0x5BB7` (`mDoStatus`). The disagreement is *temporal*:

* the status (and so the prompt's word) is **recomputed from scratch every frame** from the attention
  action list; the list is rebuilt from the live actors with a hard distance/angle test and **no
  hysteresis**;
* while Link is moving, that test passes for only **1–2 logic steps (33–66 ms)**: measured in a live
  session, 17 of the 43 action-status windows lasted 1–2 steps, and **all 17 were followed immediately
  by the Roll status** (`0x0C`), so the prompt they drew was impossible to use;
* the prompt a player reacts to is one drawn frame old (+ their own ~0.2 s), and the press is judged
  against the status of the frame it lands in. A press that lands after a 1–2 step window is therefore
  judged as `0x0C` → `procFrontRoll_init`.

So this is not "two different distance thresholds" and not "extra angle checks in the input path" —
the input path has **no** checks of its own at all. It is "the state the prompt advertises expires
before a human can press the button", made worse by a range that is only ~0.8 m in front of Link's
chest (and a ±90° front gate) and by a one-frame-stale attention list.

The engine even contains the missing idea: the lock-on list holds its target out to
`mDistXZMaxRelease` (`dAttention_c::chaseAttention`). The **action** list never uses the release
radius — it is built from `mDistXZMax` only, so an entry is dropped the instant the enter radius or
the front angle fails.

Fixed by the built-in mod **Relaxed pick ups** (§6.1, off by default).

## 2. The two halves of the mechanic

### 2.1 What the player sees: the HD CommandGuide reads one byte

The action prompt is the HD command guide (`CommandGuide_00` layout, bottom/top corner cluster of
A/B/X/Y/R/ZR words; the GameCube `main_parts1` `bawp` pane is the older equivalent and is not what
WWHD draws).

| what | code |
| --- | --- |
| the A word shown | `hdCommandGuide_c::getButtonCommand(0)` — `d/hd_screen_command_guide_extra.cpp:640` |
| where it comes from | `commandForcedInfo()->mDoCommand` = `dComIfGp + 0x5BB7` = `play.mDoStatus` (same struct layout as `mRCommand`/`mACommand` next to it, `:581-597`) |
| word table | `sGuideCommandLabels[code]` (`:796-873`) → `T_ACT_Command_NN` in `CommandGuide_00.msbt` |
| word update | `hdCommandGuide_c::updateCommandButton` (`:494`), `applyButtonCommand` (`:456`), `setButtonMessage` (`:413`), from `updateGuideMessages` (`:601`) |
| special cases with no word | `0x1A` (parry), `0x2D`, `0x2E`, `0x31`: `:512-517` |

`mDoStatus` → word, dumped from the game's own `CommandGuide_00.msbt` (EuEnglish):

| code | word | code | word | code | word |
| --- | --- | --- | --- | --- | --- |
| 0x00 | ` ` (blank) | 0x0B | **Open** | 0x1B | **Pick Up** |
| 0x01 | Look | 0x0C | **Roll** | 0x1C | Climb |
| 0x02 | Speak | 0x0E | Throw | 0x1D | Get Out |
| 0x04 | **Pick Up** | 0x10 | Sidle | 0x23 | Fly |
| 0x05 | Climb | 0x11 | Grab | 0x26 | Read |
| 0x08 | Put Away | 0x12 | Jump | 0x36 | Defend |
| 0x09 | Drop | 0x1A | ` ` (parry, blank) | 0x2E | (Pick Up; word hidden) |
| 0x0A | Check | | | 0x31 | ` ` (special A blink) |

Two labels exist but the guide hides their word on purpose (`:512-517`, they play the special-A
animation instead): `0x2D` "Throw" and `0x2E` "Pick Up".

Region note: the same table in another language pack spells `0x04` differently ("Lift" in some
builds); the code is the same.

### 2.2 What A does: `daPy_lk_c::checkNextActionFromButton`

`d/actor/d_a_player_main_03.cpp:881`. In the normal standing/moving case it does, in this order:

```
setDoStatus();                       // :943  — recomputes play.mDoStatus for this frame
if (orderTalk()) return TRUE;        // :945  — Speak/Read/Check/Look consume A themselves
if (mItemTrigger & 1) {              // :948  — A pressed this frame
    switch (mDoStatus) { ... }       // :951-986
}
...
} else if (dComIfGp_getDoStatus() == 0xC)          // :1123
    return procFrontRoll_init(0.0f);               // :1127 — the roll
```

The dispatch is a `switch` on the byte, with these cases:

| status | action |
| --- | --- |
| `0x31` | `orderZHintEvent` with the catch/Z-hint target |
| `0x1C` | `procShipReady_init` |
| `0x11` | `procPushPullWait_init(1)` |
| `0x0B` | `orderDoorEvent` (entry type 5) or `orderTreasureEvent` (type 6) |
| `0x04`, `0x1B` | `procGrabReady_init()` — the carry grab |
| `0x51` | `procJumpCut_init(0)` |
| `0x10` | `procWHideReady_init` |
| `0x12` | side step / back jump (only with a stick) |
| `0x0C` | **roll** (`0x1E`) — note: no stick needed; the stick only sets `shape_angle.y` |

So **a roll proves `mDoStatus == 0x0C` at press time.** Nothing else in the player produces a roll.

`setDoStatus` (`d_a_player_main_02.cpp:3086`) and `setDoStatusBasic` (`:3029`) build that byte:

```
setHintActor()                     // :2099  — a Z-hint target wins: 0x31
entry = mpAttnEntryA;  if (!entry) { ...; setDoStatusBasic(); return; }
type = entry->mType;
DOOR/TREASURE  -> 0x0B, then setDoStatusBasic()
SHIP           -> 0x1C, then setDoStatusBasic()
CARRY (type 4) -> 0x04 (or 0x1B for a Boko stick) **if the actor is not already carried**
SPEAK (3)/TALK (1) -> setTalkStatus() -> 0x02 / 0x26 / 0x0A / 0x01
otherwise      -> setSpecialBattle() (parry 0x1A in Ganon's Tower)
then setDoStatusBasic():
   locked on + stick to the side/back -> 0x12 / 0x0E
   stick > 0.75                       -> 0x0C            <-- "Roll"
   ...
```

`setDoStatusBasic` only writes **while the byte is still blank** (`lk_setStatusIfBlank`, `:3021`), and
`daPy_lk_c::execute` clears the byte every frame (`d_a_player_main_04.cpp:4630
dComIfGp_setDoStatus(0)`). So each frame: clear → `setAtnList()` (`:4656`) → proc → `setDoStatus()`.

**Consequence:** if an action entry gave a status (e.g. `0x04` Pick Up), the roll can not win. Only
when the entry is gone does the blank byte fall through to `0x0C`.

### 2.3 Where "Link is close enough" comes from: the attention action list

Once per frame, in the play scene's execute (`d/d_s_play.cpp:311-313`), `dAttention_c::Run`
(`d/d_attention_3.cpp:462`) re-builds both lists **from scratch**:

* `dAttention_c::initList` (`d_attention_2.cpp:77`) clears both lists (`mActionCount = 0`,
  `mActionList[]` = actor 0 / weight `FLT_MAX`);
* `dAttention_c::makeList` (`:95`) runs `select_attention` on **every actor**
  (`fopAcIt_Executor(0x024EB7E0)`), then `sortList` (`:115`) sorts each list by weight, ascending;
* an entry exists only if `dAttention_c::calcWeight` returned a non-zero weight.

`calcWeight` (`d/d_attention.cpp:182`) for the action list (`'A'`, `act_type_tbl`) does, per type:

| check | code | data |
| --- | --- | --- |
| the actor's `attention_info.flags` offers the type | `:209` | `act_type_tbl` = types 3,4,5,6,7 (Speak/Carry/Door/Treasure/Ship) with masks 0x8,0x10,0x20,0x40,0x80 (`0x101D5194`); the *player's* flags are the mask too — Link sets `0xFFFFFFFF` (`d_a_player_main_04b.cpp:239`) |
| the event condition allows it | `:214`, `check_event_condition` `:104` | `dEvtCnd_CANTALK` / `CANDOOR` |
| **front angle** | `:217`, `check_flontofplayer` `:121` | `dist_table[idx].mFrontAngleCheckBits` vs `FTP_TABLE` = {0x4,0x1,0x2} with `ANG_TABLE` `0x101D5118` = {16384, 8192, 2730} (= 180°, 90°, 30°), and `FTP_TABLE` bits 0x08..0x100 with `ANG_TABLE2` `0x101D5144` = {2730, 8192, 10922, 16384, 20024, 24576} (= 30°, 90°, 120°, 180°, 220°, 270°) against the *actor's* facing. Bit 0x1 (what all carry rows use) tests **±90° of Link's facing**; 0x4 = any direction in front (180°), 0x2 = ±30° |
| **horizontal distance and height** | `:222`, `check_distace` `:160` | `dist_table[idx]`: `mDistXZMax` (+ `mDistXZAngleAdjust * (1-|angle|/180°)^2`), `mDeltaYMax/Min` between the two *attention points* |
| ranking | `:231-237` | weight = `distace_weight(distance, angle, 0.5)` / `mWeightDivisor`; the 4 best entries are kept, index 0 = best |

`idx` is the actor's own `attention_info.distances[type]` (a u8 per type, filled with defaults in
`f_op_actor.cpp:237-244`: MISC 1, TALK 2, BATTLE 3, SPEAK 7, **CARRY 8**, DOOR 16, TREASURE 16,
SHIP 15) and may be overridden by the actor.

`dist_table` (`0x101D3CC0`, 0x1C per row), the rows that matter for carrying:

| row | xz max | xz max release | angle adj | dY max | dY min | weight div | front bits | used by |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 8 | **80** | 80 | 0 | +30 | −130 | 1 | 0x1 (±90°) | the default, e.g. a pig (`d_a_kb`), most carryables |
| 9 | **100** | 100 | 0 | +50 | −120 | 1 | 0x1 | barrel (`d_a_obj_barrel.cpp:606`) |
| 10 | 100 | 100 | 0 | +45 | −125 | 1 | 0x1 | pots (bigger types) |
| 11 | 100 | 100 | 0 | +40 | −130 | 1 | 0x1 | pots |
| 12 | 80 | 80 | 0 | +40 | −110 | 1 | 0x1 | pots |
| 18 | 200 | 200 | 0 | +400 | −120 | 1 | 0x1 | the big pig (`d_a_kb.cpp:773`: `distances[CARRY] = 0x12`) |

Pot types and their attention point (`M_attr` at `0x10040FAC`, stride 0xCC; `mAttnY` +0x08,
`mAttnDist` +0x72): types 0–15 use rows 8/9/10/11/12 (80–100 units) with `mAttnY` 25–50.

Two more facts that make the window short:

* **the attention points are chest height.** Link's is `base matrix Y + 92.5` normally
  (`d_a_player_main_04.cpp:1008-1009`, +125 only at creation), a pot's is its
  `current.pos.y + mAttnY` (25–50), a pig's `current.pos.y + mSizeRate*50 + 50`. So the horizontal
  radius is measured chest-to-object, i.e. 0.8–1.0 units of world scale that are centimetres: **less
  than a metre in front of Link.**
* **Link runs at up to 17 units/step** (`mMaxNormalSpeed = 17.0f`, `d_a_player_main_03.cpp:1356-1358`),
  i.e. ~510 units/s at 30 Hz. An 80-unit radius is crossed in **less than 5 steps** when running
  straight in, and in 1–2 steps when passing an object at the side (also because of the ±90° front
  gate).

No occlusion test is done at all (no ray cast anywhere in `calcWeight`), so the prompt can also appear
through a pot or a wall — a separate, cosmetic quirk.

### 2.4 Link's copy of the entry

`daPy_lk_c::setAtnList` (`d_a_player_main_01.cpp:1381`, called from `execute`, `main_04.cpp:4656`)
takes the target for this frame:

```
mpAttnEntryA = getActionBtnB(attention)   // :1425  (a pointer into dAttention_c.mActionList[])
mpAttnActorA = getActor(mpAttnEntryA)     // :1428
```

`dAttention_c::getActionBtnB` (`d_attention_3.cpp:616`) returns the lock-on entry for a TALK target,
else the **first** entry of the sorted action list (index 0 = best weight), skipping SPEAK entries
whose actor is gone or has `fopAc_Attn_TALKFLAG_NOTALK`.

So `setDoStatus` and the dispatch both work on this one entry, in this one frame. **They cannot
disagree.**

## 3. Frame order: why one frame is still consistent, and where the lag is

Per logic step (30 Hz):

1. `fpcM_Management` → execute pass: the scene's `dScnPly_Execute` → `dAttention_c::Run` re-builds the
   lists (`d_s_play.cpp:311-313`). This happens **before the actors run**, so it uses the world as it
   was at the end of the previous step.
2. the actors run; Link's `execute` clears `mDoStatus`, calls `setAtnList` (reads that list) and his
   proc calls `setDoStatus` / handles the A trigger.
3. the draw pass: `fpcDw_Handler` (`f_pc_manager.cpp:77`) draws, and `dMeter_Execute` (the HUD) runs
   **from the play scene's draw** — `include/d/d_meter_t60.h:4-5`: *"Two UI updates run from the draw
   path, not from the process executor ... the HUD meter's per-frame update dMeter_Execute 02593B10
   (from the play scene's draw) and the HD UI manager's screen updates after fpcM_Management"*. The
   guide is the HD UI, so both read `mDoStatus` **after** Link wrote it in the same step.

So the prompt drawn after step *N* is the status of step *N* — but the next press is judged by the
status computed in step *N+1*. That is a **one-step (33 ms) display/decision offset** on top of the
player's reaction time. And the range test itself is behind the world as well: `dAttention_c::Run`
builds the list before Link's own step (it is called once from the scene's execute and only there), so
the entry Link reads in step *N* was measured against the positions of step *N-1* — an entry can
survive for a step in which Link is already out of the window, and be missing for a step in which he is
back inside it.

## 4. Measured: the state lasts 1–2 frames while moving

Method: `WWHD_PLAYCTX_LOG=1` in `settings.ini [dev]` (port: `runtime/src/mods/play_context.cpp`,
`playctx::format`) logs `A=<mDoStatus> attn=<mpAttnEntryA->mType> proc=<mCurProc>` on every change,
read at the start of each logic step. So a line is exactly the status the frame before it was drawn
from, and the *next* line is what a press in that step is judged against.

One Outset session (≈33 000 logic steps, ~18 minutes), 43 windows with a non-blank action status
(`tools/switch/playctx_windows.py` reproduces this table from such a log):

| window length | count | what it was |
| --- | --- | --- |
| 1–2 steps (**33–66 ms**) | **17** | 16 × Pick Up, 1 × Speak — **every one ended in Roll** |
| 3–10 steps (0.1–0.33 s) | 9 | 7 × Pick Up, 1 × Sidle, 1 × Throw (only the Sidle ended in Roll) |
| ≥ 11 steps | 17 | 6 × Pick Up (standing or slow next to a pot), 11 × Throw (carrying something) |

**All 17 of the 1–2 step windows were followed immediately by `0x0C` "Roll".** Examples (step, length,
next status):

```
3567  1 step  Pick Up  -> Roll      4763  1  Pick Up -> Roll
3648  1 step  Pick Up  -> Roll      5580  1  Pick Up -> Roll
3904  1 step  Pick Up  -> Roll      6617  1  Pick Up -> Roll
3965  1 step  Pick Up  -> Roll      6950  1  Pick Up -> Roll
4453  1 step  Pick Up  -> Roll      7095  1  Pick Up -> Roll
1557  2 steps Pick Up  -> Roll      5315  1  Speak   -> Roll
```

and the roll really ran: e.g. `step 3569 A=0C proc=0x1E (FRONT_ROLL)` two steps after the 1-step
`A=04 proc=0x06 (MOVE)`.

The same trace contains no case at all of `A=0C` **with** an action entry (`attn != 255`): when the
entry is there, the status is the action's, never the roll's. That rules out "the input path has extra
checks the prompt does not have".

## 5. Secondary mismatch paths (real, but not what happens on pots/pigs)

These can also make a prompt lie, and are worth knowing when writing a fix:

1. **Another writer of `mDoStatus` after Link's execute.** The byte is global. NPC/actor code writes it
   directly (`d_a_npc_kamome.cpp:549` Fly, `d_a_npc_cb1_exec.cpp:412` Fly, `d_a_npc_md_exec.cpp:300-314`,
   `d_a_npc_os_a.cpp:230` hidden) and some use the *forced* variants
   (`dComIfGp_setDoStatusForce`, which `meterUpdateActionForce` copies into the normal byte,
   `d_meter_01.cpp:1356`). In the draw pass the last writer wins, while A is judged by what Link wrote
   in his own execute → the word can advertise something A will not do. In vanilla these writers are
   scripted situations (controlling a seagull, a cutscene, a mini-game), not free walk-around.
2. **The meter's own overrides** of the byte for message/mini-game modes
   (`meterUpdateActionForce` / `meterUpdateStatusCheck`, `d_meter_01.cpp:950-1059`, `:1375-1398`):
   `Next`/`Choose`/`Close` words while a message window is up.
3. **The guide's update gates**: `updateCommandButton` returns immediately while
   `mButtonFrames[button] == 5` (`:496`), and `updateGuideMessages` only runs when
   `mCommandChanged == 0` (`:624`). Both are transient states (button-group in/out, a menu opening);
   they can freeze the word for a few frames but cannot invent a long-lived one.

## 6. The fix as implemented: built-in mod "Relaxed pick ups"

Do **not** lengthen the prompt: the prompt is honest and drawn from the current byte every frame. The
state it advertises is what is too short. Give the *state* a grace period so that a state which was
true a moment ago is still true when the press arrives.

### 6.1 Implemented: an action-target latch at the action list's read

Off by default: switch it on in **Mods > Built-in > Relaxed pick ups** (`WWHD_MOD_RELAXED_PICK=1` at
start), saved as `mod.relaxed-picking.enabled`. Off, the game's own code runs unchanged.

| part | where |
| --- | --- |
| the latch | `runtime/src/mods/relaxed_pick.cpp` |
| the read it guards | `dAttention_c::getActionBtnB` — instruction hook `@024EE0A4` (`tools/recomp/hooks_relaxed_pick.txt`) |
| the mod switch | catalogue entry in `mods/manager.cpp`, `mods/relaxed_pick.cpp` |

It is a recompiled-build hook, so the decomp version (whose `getActionBtnB` is decompiled code) does not
carry it and the mod has no effect there; the decompilation submodule is not touched for it (AGENTS.md).

`getActionBtnB` is the single place the action list is *read* for the player: it returns the entry that
`setAtnList` stores, that `setDoStatus` turns into the prompt's word and that A's dispatch acts on. The
port runs there, before the game's scan:

* **which target**: the frame's own best action entry, in the game's own scan order (the first entry of a
  type 4–7; Speak entries are never latched — they go through `orderTalk`/the event system, which check
  the actor themselves). While the game finds a target, the hold is rearmed from it.
* **how long**: 15 logic steps (0.5 s at 30 Hz; the port's true 60 counts the same 30 Hz clock, so the
  hold is 0.5 s there too) at the default strength. A reaction is ~0.2 s plus the one step between the
  drawn prompt and the press. The mod's **Strength** slider (`mod.relaxed-picking.effect`, 0–10,
  `WWHD_MOD_RELAXED_PICK_EFFECT`) scales both numbers by `strength / 5`: 0 is off (the mod stays on), 5
  is this behaviour, 10 holds for 30 steps (1 s) and counts targets within twice the distance row's
  radius.
* **what it does when the game finds nothing**: if the hold still lasts and the latched target is still
  *in reach*, the port puts that entry back at the **end** of the action list, so any target the game did
  find this frame keeps its priority, and the game's scan (and with it the prompt and A) sees it.
* **"in reach"** repeats the game's own conditions, minus the front angle: the attention flags still
  offer the type (`act_type_tbl`), the event condition still allows a door/chest (`dEvtCnd_CANDOOR`), and
  the two attention points are inside the distance row's horizontal radius (+ the row's angle adjustment)
  and height band. Only `check_flontofplayer` is left out — that test is what running past a pot breaks,
  and while the target is within arm's reach it is exactly the part that does not matter. A target Link
  really left is out of the radius and drops at once.
* **no self-renewal**: the scan runs *before* the insertion, so an entry this mod put back can never
  rearm the hold; it expires after the 15 steps at the latest.
* **not during events/menus**: the port inserts nothing while the play scene is not free-running (event,
  pause/menu, stage change), the gates the other gameplay mods use.
* **nothing else changes**: the entry, `setDoStatus`, the prompt and A's dispatch are the game's own;
  `procGrabReady_init` and the event orders do not re-test the distance, so an entry kept for a few frames
  is all A needs.

### 6.2 Other options (not taken)

* **Latch in the player** (`setAtnList`): if `getActionBtnB` returns 0 but the previous `mpAttnActorA` is
  alive and within the release radius, keep working with it (re-resolve by PID — the list slot is
  reused). Keeps the change out of the attention unit but duplicates the geometry knowledge that lives
  in `d_attention.cpp`.
* **Data only** (`dist_table` rows 8…12: `mDistXZMax` 80→120 / 100→140, `mFrontAngleCheckBits` 0x1→0):
  proves the mechanism in one edit but changes reach for every carryable, and widens the *strict* window
  instead of adding a grace period.

## 7. Verification

* Trace: `WWHD_PLAYCTX_LOG=1`, run the same route (running past pots/pigs at speed), then count
  action-status windows and their lengths with `tools/switch/playctx_windows.py`:
  * before (mod off, `WWHD_MOD_RELAXED_PICK=0` too, for the same trace): 43 windows, 17 of them 1–2
    steps, all followed by Roll;
  * target after: no action window shorter than ~10 steps while Link moves, and the same manual test
    (20 presses on a visible prompt while running) yields **0** rolls.
* Manual acceptance: the word must stay `Pick Up` for at least ~0.3 s after it first appears while
  running; pressing A at any time while it is up must grab, not roll.
* Regression: standing still, walking, straight run-in, passing by, the big pig (row 18), barrels
  (row 9), Boko sticks (`0x1B`), doors/chests (`0x0B`), and the ship (`0x1C`) must still work; a target
  that is dragged far away must still drop (the latch must expire).

## 8. Open items

1. **The word pane's own latency is not decompiled.** `hdTextPane_c::resetMessage` (called from
   `setButtonMessage`) is in an undecompiled unit; if it fades/typewrites, the word can lag the byte by
   a few frames. That can only make the mismatch worse, never better, and is measurable with a 60 fps
   capture of the guide's corner plus the `[playctx]` trace (this was not measured; the numbers in §4
   are the status windows, not the drawn word).
2. `hdCommandGuide_c::refreshMessages` / `mCommandChanged` are undecompiled; the guide's per-frame
   update gate is known only by its two callers (`executeDisplay`, `enterIn`).
3. The same tables and the same code exist in the GameCube game (the port's decomp is verified against
   the RPX), so this is a vanilla WW/ WWHD behaviour, not an HD or port regression.
4. The latch is a port hook (`tools/recomp/hooks_relaxed_pick.txt` + `runtime/src/mods/relaxed_pick.cpp`):
   the decompilation submodule is untouched, so the verification harness and the lockstep comparisons see
   no change at all, and the decomp version (which runs decompiled code for that function) does not take
   the hook.
