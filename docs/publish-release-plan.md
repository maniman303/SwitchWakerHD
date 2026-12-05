# Release plan: manual button → tag → tolerant builds → complete **draft** release

Status: **implemented** in `.github/workflows/publish-release.yml` (2026-12-01). The shape:

> 1. You press **Run workflow** with `version` (+ `annotation`). That press is the decision.
> 2. It creates the annotated tag at that run's commit, builds the installers tolerantly, packages the zip, and
>    attaches everything to a **draft** release.
> 3. You open the draft, fix the description, click **Publish release**.

Nothing is public until step 3. This document replaces the previous drafts.

## Requirements checklist

| Requirement | Where |
|---|---|
| Manual only; the button is the decision | §2 |
| Inputs: version + annotation (tag message) | §2 |
| The workflow creates the annotated tag; never by hand | §5, §7 |
| Build Windows and Linux installers; macOS only when the `macos` input is checked (off by default) | §6 |
| Fail only if **all** platforms fail; warnings otherwise | §6 |
| `SwitchWakerHD-<tag>.zip` + `.sha256` in the release | §5 |
| Builds from the zip report the tag, so the in-game update check works (warned, never failed, when the version cannot be set) | §5 |
| All assets the installer downloads, correctly named | §8 |
| The release is a **draft** until you publish it | §7, §9 |
| PGO skipped | §8 |
| `guestmods` and **all other workflows disabled** | §10 |

---

## 1. Why this shape

- GitHub never fires a workflow for a draft release (only `published` fires), and a draft with a new tag has **no
  tag until it is published**. So "create a draft in the UI, workflow starts" cannot work.
- The standard equivalent is *automation creates the draft, a human publishes*: the button is the start, the
  Publish click is the review gate. Everything the installers need is attached while the release is still
  invisible, so players never see an empty or half-filled release.
- A tag pushed by the workflow with `GITHUB_TOKEN` does not trigger other workflows, and after §10 there are no
  other workflows anyway. Publishing the draft later fires `release: published`, but nothing listens (see §10).

---

## 2. Trigger and inputs

```yaml
on:
  workflow_dispatch:
    inputs:
      version:
        description: "Release version and tag (vX.Y.Z, e.g. v1.4.0)"
        required: true
        type: string
      annotation:
        description: "Annotated tag message (empty = 'SwitchWakerHD <version>')"
        required: false
        default: ""
        type: string
      macos:
        description: "Also build the macOS installers (Apple silicon + Intel; the slowest runner)"
        type: boolean
        default: false
      dry_run:
        description: "Rehearse (no tag push, no release); everything becomes run artifacts"
        type: boolean
        default: false
```

- No `push`, no `release: published`, no `schedule`. The button is the only trigger.
- `version` accepts `1.4.0` or `v1.4.0`, normalized to `v1.4.0`; require `^v[0-9]+\.[0-9]+\.[0-9]+$` (the format
  `make_sd.py`, `BuildInfo.cmake` and the installer's offline fallback understand).
- The run is started on a branch/commit; that commit is `github.sha`. Every checkout uses
  `ref: ${{ github.sha }}`, so a branch moving mid-run cannot change what is built or tagged.
- `concurrency: { group: publish-release-${{ inputs.version }}, cancel-in-progress: false }` so two runs for the
  same version cannot delete each other's draft.
- `dry_run` is optional but keeps the installer test path that checklist A3m/A3l use today (see §7). It rehearses
  everything except the remote side: local tag, source zip, verification, merged assets and hashes are uploaded as
  run artifacts; nothing is pushed or created.
- `macos` is **off by default**: the macOS runner is the slowest and the usual casualty. With it unchecked the
  `build-macos` job is skipped entirely and the draft simply has no macOS installers (a note in the description);
  checking it makes macOS a requested platform like Windows and Linux.

---

## 3. Jobs

```
prepare ──┬─ build-windows ─┐
          ├─ build-macos  ──┼─ publish
          └─ build-linux  ──┘
```

The three OS-specific build steps are the ones from today's `release-installer.yml` (different commands per OS, so
separate jobs, not a matrix). Workflow default permissions `contents: read`; only `publish` gets
`contents: write` plus `actions: read` is not needed (artifacts come from the same run).

---

## 4. `prepare` (ubuntu-24.04)

Outputs: `version`, `semver`, `tag_state` (`absent` | `same-commit`).

1. normalize/validate `version`;
2. look up the remote tag (API, no checkout) and resolve annotated tags to their commit:
   ```bash
   sha=$(gh api "repos/$GITHUB_REPOSITORY/git/ref/tags/$VERSION" -q .object.sha 2>/dev/null || true)
   type=$(gh api "repos/$GITHUB_REPOSITORY/git/ref/tags/$VERSION" -q .object.type 2>/dev/null || true)
   [[ "$type" == tag ]] && sha=$(gh api "repos/$GITHUB_REPOSITORY/git/tags/$sha" -q .object.sha)
   ```
   - absent → `tag_state=absent` (created in `publish`, after the gate);
   - present at `github.sha` → `same-commit` (retry; reuse);
   - present at another commit → **fail now**: bump the version (a moved tag breaks the installers' per-tag
     caches: `SwitchWakerHD-<tag>.zip`, `shader-template-<tag>.sealed`);
3. look up existing releases by tag (the releases **list**, so drafts and drafts-without-a-tag are seen);
4. warn if the commit is not on the default branch;
5. warn about the tags the update check reads: a published release whose tag is not `vX.Y.Z` (a non-version
   tag such as `devel-build`, or `v1.4.0.1`, `v1.4.1-beta`) can be what `/releases/latest` returns, and the
   game parses no other form; warn too when `version` is older than the newest published `vX.Y.Z`, because
   `/releases/latest` is "most recently published", not "highest".

---

## 5. The source zip (and why it is built in `publish`)

`SwitchWakerHD-<tag>.zip` is what the installers download and build from. It cannot come from the installer jobs:

- `cmake/version.txt` is filled by `export-subst` with `git describe --tags`; archived before the tag exists, the
  zip says `v1.3.0+N-gabc` and every build from it carries the wrong version (checklist A2);
- `tools/switch/package_release.sh` must run in a full checkout with submodules (`git submodule update --init
  --recursive`): it runs `git archive --prefix=SwitchWakerHD-<tag>/`, adds the vendored `mods/ZeldaWWHDMods`
  submodule's contents (`git archive` omits submodules; `tools/switch/zip_merge.py`, hd-minimap is built in),
  passes `tools/release/guard.py` (no game code/files/caches/keys) and sets `TZ=Etc/GMT+12` so timestamps are in the
  past wherever it is unpacked.

So `publish` does it, after the gate and after creating the tag **locally**:

```bash
git tag -a "$VERSION" -m "${ANNOTATION:-SwitchWakerHD $VERSION}" "$GITHUB_SHA"
tools/switch/package_release.sh "$VERSION"       # build/release/SwitchWakerHD-$VERSION.zip + .sha256
unzip -p "build/release/SwitchWakerHD-$VERSION.zip" "SwitchWakerHD-$VERSION/cmake/version.txt" | head -1
# must print exactly $VERSION; also check tools/switch/make_sd.py is inside
```

The same file is what makes the **in-game update check** work: `cmake/BuildInfo.cmake` turns it into
`build::version()` for every build made from the zip, and the notice compares that string with the tag of
`/releases/latest`. So `publish` does not only read it (`Set and verify the version the builds report`):

- when `cmake/version.txt` does not say `$VERSION` (an archive made before the tag, a fork without
  `export-subst`), it writes `$VERSION` and the short commit into the zip, keeps every other entry as it was
  (order, timestamps, compression) and runs `tools/release/guard.py` again — with a warning that it did;
- then it unpacks the zip and runs `cmake/BuildInfo.cmake` on it, exactly as a player's build reads it, and
  compares the result with `$VERSION`. A disagreement (`dev`, another `vX.Y.Z`) is a **warning**, never a
  failure: the release is still usable, but its builds would not offer the update.

Why it matters: `build::version()` must parse as `[v]X.Y.Z` (`update_notice_core.h`); a build that reports
`dev` skips the check entirely ("A development build: it does not check for updates").

The tag is pushed only right before the draft is created (§7), so a failure while packaging leaves no remote tag.
Set `user.name=github-actions[bot]` + its users.noreply email first: annotated tags need an identity.

---

## 6. Build jobs and the failure policy

| Job | Runner | Command |
|---|---|---|
| `build-windows` | `windows-latest` | `dotnet publish installer/windows/SwitchWakerHD.Installer.csproj -c Release -p:Version=$SEMVER -p:WwhdRelease=$WWHD_RELEASE -o installer/bin` |
| `build-macos` | `macos-latest` | **only when `macos` is checked:** `DOTNET=dotnet installer/build-mac.sh "$VERSION"` → AppleSilicon + Intel zips |
| `build-linux` | `ubuntu-24.04` | `DOTNET=dotnet installer/build-linux.sh "$VERSION"` → x64 + arm64 tarballs |

- `WWHD_RELEASE` stays empty (the installers then follow `releases/latest` at run time, which is correct: the
  draft is not "latest" anyway). If a `prerelease` input is added later, set it to `$VERSION`.
- Steps: checkout `@v5` at `github.sha`; `setup-dotnet@v4` 8.0.x; **build** (`id: build`,
  `continue-on-error: true`); **upload artifact** (`id: upload`, `if: steps.build.outcome == 'success'`, names
  `installer-windows` / `installer-macos` / `installer-linux`, `retention-days: 7`); **record**
  (`if: always()`), which writes `built=true/false` and a `::warning::` when false.
- **Job-level `continue-on-error: true`** on all three build jobs, because a macOS runner that is never allocated,
  a timeout or a dead runner fails the job outside any step; without it the run turns red.
- The trap: with job-level `continue-on-error`, **`needs.<job>.result` reports `success` even for a failed job**.
  The gate must use the jobs' `built` **outputs** (empty when the job never ran), never `needs.*.result`.
- The gate is the first step of `publish`; only requested platforms count:
  ```bash
  ok=0; failed=""
  [ "$WINDOWS" = true ] && ok=$((ok+1)) || failed="$failed windows"
  if [ "$MACOS_REQUESTED" = true ]; then
    [ "$MACOS" = true ] && ok=$((ok+1)) || failed="$failed macos"
  fi
  [ "$LINUX" = true ] && ok=$((ok+1)) || failed="$failed linux"
  [ "$ok" -gt 0 ] || { echo "::error::every requested platform failed; nothing to publish"; exit 1; }
  ```
  (`$WINDOWS`, `$MACOS` come from the `built` outputs; `$MACOS_REQUESTED` from the input.)
- A failed platform is a red job inside a green run, a warning annotation and a summary row; it is not "skipped"
  (GitHub only shows skipped for conditionals), and the draft's description names it. **A macOS job skipped because
  `macos` was off is not a failure**: the summary says "not requested" and the draft says macOS is not included.
  If every requested platform fails: no tag, no draft, red run.

---

## 7. `publish` — exact order

Runs on `ubuntu-24.04`, `permissions: contents: write`, `if: always() && needs.prepare.result == 'success'`.

1. **Checkout** at `github.sha` with `fetch-depth: 0` (tags and history for `git archive`/`git describe`), set the
   git identity.
2. **Gate** (§6). Exit 1 if nothing built. In `dry_run`, continue through step 7 to rehearse, then skip 8–11.
3. **Create the annotated tag locally** if `tag_state == absent`; fetch it if `same-commit`.
4. **Package + verify the source zip** (§5) and copy it into `dist/`.
5. **Download the installers**: `actions/download-artifact@v5`, `pattern: installer-*`, `merge-multiple: true`,
   `path: dist` (at least one exists thanks to the gate).
6. **Hash everything**: regenerate `<file>.sha256` for every file in `dist/` with `sha256sum` (`hash  name`).
7. **Shader template (optional)**: if the repo secret `SHADER_TEMPLATE_DEPLOY_KEY` exists, fetch the pinned commit
   per `tools/switch/shader_template.ref`, verify its SHA-256 and the `WSME0001` magic (the code is in
   `tools/switch/attach_shader_template.sh`; that script hardcodes `--repo centollOS/SwitchWakerHD`, so add a
   `--repo` option or fetch inline), and put `shader-template.sealed` + `.sha256` in `dist/`. No secret, no access
   or a mismatch → `::warning::` and continue without it (the installers and `make_sd.py` tolerate its absence).
8. **Delete any existing release for the tag** (by id from the releases **list**, so drafts without a tag are
   covered; **keep the tag**). This is the "scrap the old release" requirement: after this step a previous draft
   or published release no longer exists; the new draft below takes its place.
9. **Push the tag** (if step 3 created it).
10. **Create the draft with all assets, but do not publish it**:
    ```bash
    gh release create "$VERSION" --verify-tag --draft --title "$VERSION" --notes-file notes.md dist/*
    ```
    `--draft` stops `gh` after creating the release and uploading the assets; the release stays invisible.
11. **Summary**: platform table (built/failed), asset list with sizes and hashes, tag + commit, and a line saying
    "draft ready: edit and Publish release". In `dry_run`, upload `dist/` as one artifact (`release-rehearsal`)
    and stop before step 8.

The workflow **never publishes**. Step 3 of the user's flow is a human click.

---

## 8. What the draft contains

| Asset | Source | Required |
|---|---|---|
| `SwitchWakerHD-vX.Y.Z.zip` + `.sha256` | `publish` (tag) | yes |
| `SwitchWakerHD-Installer.exe` + `.sha256` | `build-windows` | yes* |
| `SwitchWakerHD-Installer-macOS-AppleSilicon.zip` + `.sha256` | `build-macos` (when `macos` is checked) | optional |
| `SwitchWakerHD-Installer-macOS-Intel.zip` + `.sha256` | `build-macos` (when `macos` is checked) | optional |
| `SwitchWakerHD-Installer-linux-x64.tar.gz` + `.sha256` | `build-linux` | yes* |
| `SwitchWakerHD-Installer-linux-arm64.tar.gz` + `.sha256` | `build-linux` | yes* |
| `shader-template.sealed` + `.sha256` | private repo, pinned | optional |

\* present only for requested platforms that built; at least one full set is guaranteed by the gate. **No PGO**
profiles (`pgo-profile-*.zip`) are produced — deferred, and the installers/`make_sd.py` handle their absence.

Names are fixed: the installers compose URLs from the tag and these names, and `INSTALL.md` links to
`/releases/latest/download/<fixed name>`.

### Draft description

Short and editable before publishing. The workflow fills the tag and the platform warning(s):

```markdown
SwitchWakerHD **$VERSION** runs *The Wind Waker HD* (Wii U, version 0: USA `00050000-10143500` or Europe
`00050000-10143600`) natively on a Switch with custom firmware. The game is recompiled from your own dump;
nothing from the game is in here.

## Install
- **Windows 10/11**: `SwitchWakerHD-Installer.exe`
- **macOS**: `SwitchWakerHD-Installer-macOS-AppleSilicon.zip` or `…-Intel.zip`
- **Linux**: `SwitchWakerHD-Installer-linux-x64.tar.gz` or `…-linux-arm64.tar.gz`
- **By hand**: `SwitchWakerHD-$VERSION.zip` (see `INSTALL.md` inside)

Your saves and settings stay when you build a newer release over the old one.

> [!WARNING]
> The macOS installers could not be built for this release (the CI build failed). Use an earlier release for
> macOS, or build by hand from the zip.
```

The warning block appears only for missing platforms; installer lines for missing platforms are omitted.

---

## 9. Publishing, retries and replacement

- **Publishing** (the human step): open the draft, edit the description, click *Publish release*. All assets are
  already attached, so the public release is complete from its first second. Publishing fires
  `release: published`; after §10 nothing listens, so nothing rebuilds or duplicates.
- **Retry before publishing** (e.g. macOS failed): run the workflow again with the same version on the same
  commit. `prepare` finds the tag at the same commit, `publish` deletes the old draft and creates a fresh one.
- **Re-running after publishing**: the old release is deleted (step 8) and replaced by a new draft; you must click
  Publish again. Only do this for the same commit/version — the zip is byte-identical; a moved tag would leave
  players' per-tag caches stale, which is why `prepare` fails when the tag points at another commit. For changed
  code, bump the version.
- **Abandoned draft**: delete the draft and the tag (`git push origin :refs/tags/<tag>`) by hand; nothing is
  public.
- A tag ruleset protecting `refs/tags/v*` against updates/deletions is recommended: "never move a tag" then
  becomes a repository rule.
- The tagger is `github-actions[bot]` (the workflow pushes it); the tag message is the `annotation` input, passed
  through `env:` so it is never shell-interpolated.

---

## 10. Every other workflow is off

The draft is published by a human (`release: published`) and the release relies on the tag pointing at the commit
that was built. Any other workflow that runs automatically or can publish must be off.

| Workflow | Triggers before | Action |
|---|---|---|
| `release-installer.yml` | `release: published`, dispatch | **replaced** by `publish-release.yml` (file renamed); the `release` trigger is gone |
| `release.yml` | dispatch (can `gh release create`) | header now says **DISABLED**; keep it off in the Actions UI (it is manual-only, so the header is the only in-repo guard) |
| `guestmods.yml` | every push to every branch, PRs | **done:** triggers changed to `workflow_dispatch` only |
| `decomp-windows.yml` | push (`devel`, `main`), PRs | **done:** triggers changed to `workflow_dispatch` only |
| `reopen.yml` | issue comments | **done:** triggers changed to `workflow_dispatch` (the job's condition skips a manual run; re-add `issue_comment` to bring it back) |
| `toolchain-check.yml` | weekly schedule + dispatch | **done:** the `schedule` trigger was removed; manual only |
| `linux.yml`, `windows.yml`, `android.yml`, `android-toolchain.yml`, `android-display-smoke.yml`, `decomp.yml` | dispatch | already manual-only; nothing runs unless someone presses the button |
| **`publish-release.yml`** | dispatch | **the only release path** |

Nothing but the release workflow can start by itself now. For a *full* disable (no manual runs either) of the
workflows that are still manual-only, use GitHub → **Actions** → select the workflow → **"…" → Disable
workflow**; this is a repository setting, not a file change. `release.yml` should stay disabled permanently
because it can create releases; the CI ones can be re-enabled later (they do not publish), but while they are off,
"the tag points at a commit CI already tested" is on the maintainer: run the checks you need locally before
pressing Run workflow.

---

## 11. Files touched

| File | Change |
|---|---|
| `.github/workflows/publish-release.yml` | **new**, from `release-installer.yml` (`git mv`): `prepare` + three tolerant build jobs + `publish` (tag, source zip, hashes, optional template, draft). |
| `.github/workflows/release-installer.yml` | removed by the rename; its `release: published` trigger and `softprops` uploads are gone. |
| `.github/workflows/guestmods.yml` | triggers changed to `workflow_dispatch` only. |
| `.github/workflows/decomp-windows.yml` | triggers changed to `workflow_dispatch` only. |
| `.github/workflows/reopen.yml` | triggers changed to `workflow_dispatch` only. |
| `.github/workflows/toolchain-check.yml` | weekly `schedule` removed. |
| `.github/workflows/release.yml` | header marks it DISABLED; keep it off in the Actions UI. |
| `docs/release-checklist.md` | H1 is the workflow (draft → edit → Publish); PGO stays manual; A3m/A3l use `dry_run`. |

---

## 12. Gaps and decisions

| # | Question | Recommendation |
|---|---|---|
| 1 | Rename `release-installer.yml` → `publish-release.yml`? | **Done** (`git mv`). |
| 2 | `dry_run` input? | **Done**; it preserves A3m/A3l and rehearses the zip. |
| 3 | `prerelease` input? | Optional, later; if added, build with `WwhdRelease=$VERSION`, create the draft with `--prerelease`. |
| 4 | Shader template | Implemented best-effort with `SHADER_TEMPLATE_DEPLOY_KEY`; absent → warning, release without it. |
| 5 | Repo URL inconsistency | **Done for a player's build:** `installer/shared/EngineBase.cs` and `tools/switch/make_sd.py` (`RELEASE_ASSET`) download from `maniman303/SwitchWakerHD`. The maintainer scripts for the private shader manifest (`attach_shader_template.sh`, `update_shader_template.sh`) still name `centollOS`; a player's build never runs them. |
| 6 | Missing platform = 404 links in `INSTALL.md` | Warn in the draft description; do not ship stale assets from an older release. |
| 7 | "Disable all workflows" scope | Automatic triggers are removed (§10); for no manual runs either, disable the remaining manual-only workflows in the Actions UI; never re-enable `release.yml`. |
| 8 | Commit not green | `prepare` warns; optionally refuse a red commit (query check runs). |
| 9 | Protected tags / token | `publish` needs `contents: write`; tag protection must allow the workflow's push. |
| 10 | First live run | `dry_run`, then a throwaway version, then the real one. |

---

## 13. Test plan

1. YAML parses; every `needs.*.outputs.*` exists.
2. `dry_run: true` with **`macos` unchecked (the default)**: Windows + Linux build, no macOS job runs, zip +
   verification, merged `dist/` as a run artifact, no pushed tag, no release. Repeat with `macos` checked: three
   builds.
3. Happy path with a test version: annotated tag, **draft** with the full asset set, names/hashes exact, release
   still a draft; publish it in the UI; `releases/latest` resolves to it; zip's `cmake/version.txt` == version.
   With `macos` off, the draft has no macOS assets and says so.
4. Force one platform to fail: green run, warning + summary row, draft warns and omits that platform; re-run the
   same version/commit replaces the draft. (With `macos` off, forcing Windows to fail still publishes Linux only.)
5. Force all requested platforms to fail (Windows + Linux with `macos` off): red run, no tag, no draft.
6. Same version on a different commit: `prepare` fails with the bump message.
7. No shader-template secret: draft without the template; installer falls back.
8. Publish the draft → no other workflow runs (all disabled).
9. Zip check on the console (A1/A2) and the Windows installer from the published release (A3/A3v).

---

## 14. Implementation checklist

- [ ] Rewrite `release-installer.yml` (recommended `git mv` to `publish-release.yml`) as §2–§7.
- [x] `prepare`; three build jobs with job-level `continue-on-error` + `built` outputs; `publish`.
- [x] Remove `release: published`, `softprops/action-gh-release` and the build-time `.sha256` steps.
- [x] Tag creation/push, `package_release.sh`, zip verification, uniform hashes, draft creation (`--draft`, no
      publish), notes with platform warnings, summary.
- [x] Disable the automatic triggers of every other workflow (§10); `release-installer.yml` renamed/replaced.
- [x] `docs/release-checklist.md` H1 + A3m/A3l.
- [ ] Add a `refs/tags/v*` protection ruleset; keep `release.yml` disabled in the Actions UI.
- [ ] Test §13 (`dry_run` first), then the first real draft → review → Publish.
