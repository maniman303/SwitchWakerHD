# Wind Waker 3D (3DS): what this Switch port can take from it

Date: 2027-01-02. Research only: nothing is implemented, built or measured, and the console was not touched.

Source studied read-only: `EstebanPdN/wind-waker-3d` at `f6033cd` (2027-01-02), a port of the **GameCube** game to
the 3DS. Below, `3DS:` paths are in that repository, other paths in this one.

## 0. Summary

The 3DS port is fast mostly because it **rewrote the game's source**: a new renderer instead of GX, and native edits
to hot loops. We run recompiled HD code, so each idea needs a function or instruction hook, and the renderer itself
does not transfer. What does transfer is a handful of exact CPU shortcuts (collision first), a few renderer ideas
and some test methods.

Ranked by what our own profiles say is worth the work. Costs are main-thread time from our profiles. They are the
**size of the target, not the expected gain**.

| # | Idea | Target cost here | Same result? | Effort | Verdict |
|---|---|---|---|---|---|
| 1 | Collision: whole-query shortcuts (§2) | 3.0-3.3 ms at Grandma house (`grandma-30fps-plan.md:60`) | exact | medium to large | **do the census first** |
| 2 | Room-floor ground cache (§2.4) | part of 1 | exact if invalidated right | small to medium | best first prototype, if the census shows repeats |
| 3 | Plant mass-check early reject (§3) | ~0.43 ms with divide info (`grandma-30fps-plan.md:157`) | expected exact, untested on 3DS | small | good small item |
| 4 | Skip off-screen JPA particles in the draw hook (§5) | JPA ~10% of main at WarpD, Xboss0 | same picture if the bound is conservative | small | **count off-screen share first** |
| 5 | Cached static shadow casters (§7.1) | shadows ~66% of draws (`culling-research.md:63-66`) | changes shadows | large | only with an owner decision |
| 6 | Low-resolution layer for stacked weather sprites (§7.2) | not measured here | **no** | medium | only if a scene is shown to be fill-bound by it |
| 7 | `cM_rad2s` without `fmod` (§4) | not visible in profiles | exact | very small | cheap, low value |
| 8 | Sea, animation, sound (§4, §6, §8) | sea ~1-1.8 ms, animation ~1.8 ms | mixed | large | mostly does not transfer |

No idea here has a measured gain for HD. The 3DS port publishes almost no per-item gains either: its one
before/after table lumps the collision cache, shader and command-builder work together (3DS:
`Documentation/technical/renderer.md:316-333`; mean logic step in the Cavern 18.02 to 14.75 ms on a New 3DS).

## 1. Ground rules before porting anything

1. **Do not copy code.** `shadow-3ds-hd-analysis.md` records that the 3DS repository lists no licence for
   `Source/render` and `Source/port`. Reimplement the design.
2. **Rewritten game functions may be a legal problem.** A native star function was ruled out because it would put
   the decompiled (Nintendo's) code into the published runtime (`cpu-threading-plan.md:355-356`). A native collision
   walk or sea fill is the same kind of thing. Caches and early-outs *around* the original are much less exposed.
   **The owner should decide this before §2.2-2.3 or §4 are started.**
3. **Logic results must stay bit-exact.** Actor visibility and collision feed the RNG and the game state
   (`culling-research.md`). Verify with `_orig` comparison and lockstep.
4. **A native hook on a recursive leaf can lose.** The per-group `GroundCrossGrpRp` hook took 3.21% against 2.50%
   for the recompiled original and was reverted (`grandma-30fps-plan.md:41`). It must not be retried. Hook the
   **top of the query** or a single call site instead.
5. **HD is not the GameCube game.** Check each function's HD shape in `decomp/` first. The decomp is read-only.

## 2. Collision

The HD code has the same structure the 3DS port optimised: `cBgS::LineCross` (`02008860`) and `cBgS::GroundCross`
(`02008974`) walk all 256 `m_chk_element` slots for every query (`decomp/wwhd_src/SSystem/SComponent/c_bg_s.cpp`),
and so do several `dBgS` queries (`d/d_bg_s.cpp:749-864`). All the main descent functions are near the top of
`tools/recomp/hot_functions.txt`, which is ordered by call count (`0200B380`, `024F3498`, `025170D8`, `024F326C`).

### 2.1 Census first

This is already Phase 3 of `grandma-30fps-plan.md`. Add these counters, which decide between the ideas below:

- queries per step, per kind (ground, line, wall, roof);
- used slots per query (how much of the 256-slot walk is empty);
- exact repeat rate of ground queries across steps, split into room meshes and actor meshes.

For scale: the 3DS author counted 310 ground queries per step in one cavern, mostly from movable boxes
(3DS: `renderer.md:353`).

### 2.2 Shortcuts the 3DS port uses

All are in 3DS: `Source/game/src/SSystem/SComponent/c_bg_{s,w}.cpp` and `d/d_bg_{s,w}.cpp`.

| Shortcut | How it works | HD counterpart |
|---|---|---|
| Used-element list | a packed array of used slots, in slot order, each with its root box; rejected before any call | `cBgS::Regist`/`Release` keep it up to date |
| Box test in the parent | test the child's box before recursing, so a rejected child costs no call | `LineCheckGrpRp` `0200AB4C`, `GroundCrossGrpRp` `0200B380` |
| Flat group cache | tree index, first child and next sibling copied next to the group box | HD re-reads `pm_bgd->m_g_tbl` per group |
| Wall bounds once | cylinder extents computed once, refreshed only after a leaf moved it | `dBgW::WallCorrectRp` `024F326C` calls `cM3d_Cross_AabCyl` at every node |
| Water/lava kind mask | skip meshes whose root children have no such group | `dBgS::SplGrpChk` `024EF7C0` |
| Group filter at one depth | `ChkGrpThrough` called only where it can act (depth 2) | HD dispatches it at every group; check what each override does first |

The 3DS results are exact: `groundaudit` and `probe` compared 80,000 ground and 32,000 other checks with the
original walk, and `Tools/checks/wall_bounds.cpp` covers the bounds (3DS: `renderer.md:353-363`).

The integer-compare versions of `CalcPlane`/`ClassifyPlane`/`MakeBlckBnd` are **not** worth copying: they work
around the ARM11's slow float compares, which the A57 does not have.

### 2.3 How to apply them here

Replace a **whole entry** (`cBgS::GroundCross`, `LineCross`, `dBgS::WallCorrect` `024EF5CC`) with a native walk down
to the leaves, calling the guest only for the leaf checks. That avoids the per-node register spills that sank the
old hook. The virtual filters (`ChkPolyThrough`, `ChkGrpThrough`) must be honoured. This is the large version and
rule 2 applies to it.

### 2.4 Room-floor ground cache (the small version)

3DS: `c_bg_s.cpp:28-99`. A 1024-entry table that remembers the **room mesh's** contribution to a ground query.

- Key: exact bits of x, y, z and the current lower bound, the room slot, and the values (not pointers) of the
  filter flags.
- Only fixed room meshes (actor `fpcNm_BG_e`). Actors and moving platforms are always checked live, in the original
  order.
- A generation counter invalidates everything on register, release, `cBgW::Set` and attribute changes
  (`ChangeAttributeCodeByPathPntNo`).
- `groundaudit` mode runs the original on every hit and counts differences: 203,518 hits, no difference.

Here it can be an instruction hook around the per-mesh call inside `cBgS::GroundCross`, so the original walk stays
as it is and no game code is rewritten. Extra invalidation we need and the 3DS does not: save-state and portable
state load, stage change, and anything that adds or edits collision (Mod Stages, the story-mode collision mods).
Ship it with a Dev tab switch and an audit counter, as `AGENTS.md` requires.

Other callers of `GroundCrossGrpRp` (camera probes, wind) that do not go through `cBgS::GroundCross` would not
benefit; the census should say how many there are.

## 3. Plant mass checks

3DS: `d/d_cc_mass_s.cpp:86` with `cCcD_DivideArea::FarFrom`. Hundreds of plants call `dCcMassS_Mng::Chk`; the port
returns early when the query is nowhere near the divided area, before building the box and divide info.

HD `dCcMassS_MngNative::Chk` (`025170D8`) runs the constructor, centre set, box and divide-info calculation before
testing anything. An early return must still leave the same state behind: `*actor` null, the `hit` fields zeroed,
and `mCylAttr` either written as before or proven unread afterwards (the 3DS port leaves it stale). HD also has
branches beyond the area list; all of them must be shown to miss. No 3DS test covers this one.

## 4. Math and sea

**`cM_rad2s` (`02019510`).** HD computes `cM_fmod(angle, period)` on every call. For `|angle| < period` the result
is the angle itself, so a hook can skip `fmod` there and fall back to the original otherwise (NaN included). The
3DS port checked its variant over 119 million angles (`Tools/checks/angles.cpp`). It is a leaf near the
top of the call-count list (`hot_functions.txt` line 75); its time here is not visible in the profiles.

**Sea heights.** The 3DS port computes wave heights lazily in 8x8 tiles because the camera reads about a third of
them (`port/sea_table.hpp`, bit-exact over 36 million heights). **This does not transfer:** HD `fillVtxBuf`
(`0246C5E8`) reads all 65x65 heights into the vertex buffer on every draw, and `execute` (`0246C088`) always
computes them (it has no early return when the sea is culled). The only route is a NEON rewrite of both loops,
where rule 2 applies. Profile size: `execute` 0.7-1.0%, plus `wave_move` about 1%.

Also in the 3DS port and of little use here: a 64-entry cache of wave triangle planes for buoyancy queries, and a
new sea mesh with five LOD rings (changes the picture).

## 5. Particles

We already have native JPA hooks, prefetch and draw batching. One 3DS idea is missing as far as the reports show:
**do not build vertices or draws for particles that are off screen** (`JPADraw::isUnseen`, `render::unseen`).
Simulation still runs, so game state is unaffected. The 3DS check `Tools/checks/sight.cpp` dropped 1.34 million of
2 million random balls without one wrong rejection.

Here: a sphere-against-frustum test in `hooks_jpa.cpp` before emitting a billboard. Conditions: a conservative
radius (rotation, scale, stretch), every camera that draws that list, and interpolated frames. Count how many
particles are off screen in WarpD and Xboss0 first; the GPU already clips them, so only CPU and command cost is
saved.

Their shared-vertex "sheets" for stripes and wakes are tied to their renderer. `JPADrawExecStripeCross` shows in our
profiles (0.88%), but no transfer path is clear.

## 6. Animation and models

Mostly **does not transfer**: HD animates through `agl`/`WorldSkeleton` and `AnimationCurve`, not the GameCube J3D
envelope and key search that the 3DS port rewrote (`calcWeightEnvelopeMtx`, `keyFrameS`).

The one general idea is **deferred skinning for culled actors** (`port::deferVisualEnvelopes`): joints, callbacks
and timing run, the weighted matrices are computed only if the model is drawn. The 3DS port enables it actor by
actor because anything that reads the matrices of a culled model would see old ones. Not recommended here without
evidence that culled actors are skinned and that it costs real time.

## 7. Renderer and GPU

### 7.1 Static shadow casters drawn once

Placement, constants and an adaptation plan are already in
[shadow-3ds-hd-analysis.md](shadow-3ds-hd-analysis.md), written for stability. The **performance** angle is the
draw count: shadows are about 66% of our draws. The 3DS rules (`painter.cpp:1018-1142`):

- keep the static layer while the sun has turned less than 0.3° and the centre moved less than 0.2 of the reach;
- snap the centre to whole texels;
- copy the static image each step and draw only moving casters into the copy;
- never rebuild the near and far layers in the same step.

Limits: it needs fixed-extent cascades (ours are fitted and drift), a way to tell static casters from moving ones,
and wind-animated foliage is not static. `shadow-history.md` lists a static caster cache as never built. The owner's
rule bans freezing casters *as a flicker fix*, so ask before using it even for speed.

### 7.2 Stacked weather sprites in a small layer

With 48 or more visible full-screen weather quads, the 3DS port draws them into a 64x128 target and composites it.
Ice Ring Isle: mean GPU 19.15 to 14.62 ms (3DS: `renderer.md:423-442`). It is **not identical** (mean difference 1 of
255, maximum 9) and it is a resolution reduction, which this project does not accept as a fix by default. Only worth
raising if a profile shows an HD weather scene bound by blending.

### 7.3 Smaller notes

- **One vertex shader per common path.** The 3DS build folds known branches into six specialised shader entries and
  checks symbolically that each output is the same (`Tools/3ds/scene_paths.py`). Our analogue would be specialising
  translated Latte shaders on uniform branches; it adds variants to the shader template (issue #88) and no evidence
  says vertex shading limits us.
- **Per-draw GPU cost mode** (`render::costs`): a test picture where every draw is submitted and timed alone. Useful
  to attribute GPU time below pass level.
- **Dropping the least visible effects first under load, with a fade** (`hd.cpp:55-57`): a good method if this
  project ever allows adaptive quality.
- Already covered here: state de-duplication, batched particle draws, skipping draws nobody sees (GamePad pass).

## 8. Sound, loading, memory, build

| 3DS technique | Here |
|---|---|
| Integer reimplementation of the DSP mixer with assembly kernels | we have native AX and two native DSP hooks; ARM11 kernels do not transfer |
| JAudio: loop only over active channels and volume envelopes, skip unchanged mixer values (`JASTrack.cpp`, `JASChannel.cpp`) | HD has `TTrack::updateTimedParam` `02817B98` and `TChannel::updateMixer` `02814524`; audio runs on core 0, which has room, so low priority |
| One converted, uncompressed, 512-byte-aligned data file with read-ahead | load time was not examined; no evidence it is a problem |
| Per-file-read log (offset, ms, did the caller block) | cheap if load hitches are ever chased |
| Freed guest memory held until the GPU has drawn it (`JKRExpHeap.cpp`) | remember this pattern if zero-copy MEM2 ever shows stale-geometry corruption; none is claimed here |
| PGO from a committed profile, `-fprofile-partial-training`, hot-section link order | already done (`cmake/SwitchPgo.cmake`, `tools/switch/hot_order.py`) |
| `-ftrivial-auto-var-init=zero` off for hot files | not relevant to recompiled code |
| `__builtin_prefetch` of the next list entry | done in JPA; could be tried in a native collision walk (64-byte lines on A57) |

## 9. Testing and measuring

These are the cheapest things to adopt, and they fit the no-screenshot rule.

- **Audit mode for every cache or shortcut:** on a hit, also run the original and count differences. (We have
  `WWHD_HOOK_CHECK` for audio; extend the habit.)
- **Host equivalence checkers** for rewritten math: millions of random and edge inputs, old against new, bit for
  bit, with faults planted on purpose to prove the checker sees them.
- **Judge pace per presented frame** (`Tools/checks/pace.py`): every refresh must show a new picture, peaks (not
  means) are reported, with a stated reserve; runs with diagnostics on are rejected.
- **Scripted test plans** (warp, time of day, camera, input, `measure NAME N`): our debug server has the parts; a
  plan runner would make scenes repeatable.
- **Late pictures attributed with their own build/GPU cost**, carried with the buffer, so queued frames do not
  pollute a measurement.
- Do **not** copy their kernel-stack sampler; its own documentation calls it unsafe.

## 10. Frame pacing and 60 fps

Relevant only as reference: our interpolation is experimental and off.

- Pacing (3DS: `port/src/frame.cpp`): a late step is caught up by the following ones, debt over 4 refreshes is
  dropped, and one refresh of lead is built when play starts so one slow step does not repeat a picture (at the cost
  of that much latency). Our boss bursts sit at a p95 near 33.3 ms; whether our presentation queue already gives
  that cushion was not examined.
- Interpolation rules that may be worth comparing with `interp.cpp`: no blend when the camera turns more than about
  35° or moves more than 800 units, or a model moves more than 500 units; culling must miss both the halfway and the
  current view.

## 11. Suggested order

1. Owner decision on rule 2 (native rewrites of decompiled functions).
2. Collision census (§2.1). It is needed either way.
3. Ground cache with audit (§2.4) if repeats are high; mass-check early reject (§3).
4. Off-screen particle count, then the JPA skip (§5).
5. Whole-query collision rewrite (§2.3) only if 1-3 leave enough on the table.

## 12. Not checked

- Nothing was run: no build, no 3DS check program, no console test. All 3DS numbers are the author's.
- The 3DS repository's history is squashed, so optimisations without a comment may be missing, and not every actor
  file was read.
- HD functions were read in `decomp/` for collision, mass checks, `cM_rad2s` and the sea; particle, audio and
  animation counterparts were only located or inferred.
- Our newest full profiles are from 2026-12-20 or earlier; re-profile before starting any item.
