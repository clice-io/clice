---
name: release
description: Read before any release work — instant builds, nightlies, stable tags, publishing, release workflows — or symbolizing a user's crash log.
---

# Releases

## Versioning

One version number everywhere: git tag `vX.Y.Z` == extension version == release
page. Odd minor = pre-release channel, even minor = stable (the VS Code
Marketplace convention). The root `VERSION` file holds the latest stable
version (`X.Y.Z`, updated by a dedicated release commit right before a stable
tag, with no follow-up revert needed). On that release commit (or a checkout /
archive of tag `vX.Y.Z`), `bazel/workspace_status.{sh,cmd}` stamps the binary
with `X.Y.Z` verbatim. On every other commit it advances the even minor to the
odd development minor and stamps `X.<odd>.YYYYMMDD+g<sha>` (UTC commit date,
plus `-dirty` on tracked local changes). Nightlies compute `X.<odd>.YYYYMMDDHH`
(UTC hour) on that odd minor automatically. The versions in `pixi.toml` and
`editors/vscode/package.json` remain permanent placeholders (`1.0.0`); the vsix
version is injected from the tag by CI. A local `vsce publish` with the placeholder is rejected by the
Marketplace once `v1.0.0` is out — intentional accident protection. Open VSX has no such
guard: a local `pixi run publish-ovsx` publishes the placeholder version for
real, so leave Open VSX to CI.

## Tier 1 — Instant builds (every green CI run)

Nothing to operate. Every `main` push and PR run repackages the test-suite
binaries, their debug info stripped, into `vsix-build-<target>` workflow artifacts, and
the raw binaries are in `build-<triple>-<type>` artifacts. To hand a
fix to a user: point them at the run's artifact (GitHub login required), or
have them set `clice.executable` to the extracted binary.

## Tier 2 — Nightly (pre-release channel)

`nightly.yml` runs daily (cron) or via `gh workflow run nightly.yml`:
skips when main has no new commits, otherwise tags the nightly version and
**promotes** — nothing is rebuilt. Every main CI run already packages the
binaries its test suites validated (the build jobs build the packages);
nightly picks the newest main commit whose green run still has live
package artifacts (path-filtered runs such as docs-only commits build
nothing), tags exactly that commit, downloads its packages, attaches them
to a GitHub pre-release plus the Marketplace and Open VSX pre-release
channels, and
prunes odd-minor pre-releases older than 30 days or beyond the newest 25
(the Zed extension reads only the first 30 releases, which must keep the
newest stable one). Promotion fails loudly
if no packaged green run exists. A nightly can tag only a commit whose
`.github/workflows/` are main's: GitHub refuses `GITHUB_TOKEN` any other,
since a tag makes its commit's workflows runnable. Every change to them
builds (`main.yml`'s path filter) and every main commit gets a run of its
own, so the pick lacks them only while that change's `main` run is red or
still running; the nightly then fails before tagging, naming the change:
rerun its run green (`gh run rerun <id> --failed`), or wait for it. Once tagged, it dispatches the ecosystem
run (`ecosystem.yml`, `ecosystem/README.md`) on that commit with the
packages' CI run: every real project's regression and perf jobs, report
only; perf measures clice against the nightly before (what clice spends 1.2×
of is listed, 1.5× under three pairs of samples), on Sundays against clangd. A failed nightly just means no nightly
that day — fix main and rerun via dispatch, with the maintainer's
approval like any release trigger.

Every GitHub release, nightly or stable, is created as a draft and
published by `publish-clice.yml` only once all eight platform archives are
attached: drafts are hidden from anyone without push access, so no user's
editor extension ever installs from a half-uploaded release. A failed promote job leaves
the draft behind; `gh run rerun <id> --failed` finishes and publishes it.

The vsix packaging matrix runs in parallel, but release upload and
registry publishing happen in one serial job (`publish-release`) with
5 attempts per vsix — concurrent publishes trip Marketplace internal
errors (TF400898). Open VSX (org secret `UPLOAD_VSX_EXT`, namespace
`clice-io`) publishes the same vsix after the Marketplace step and runs
even when that step failed, so neither registry blocks the other; it
checks the token with `ovsx verify-pat` first and is skipped with a
notice when the secret is empty. The job is rerun-safe: `gh run rerun <id> --failed`
re-uploads with `--clobber` and skips already-published versions, so a
transient registry failure is recovered by rerunning just that job —
never by a new tag.

The binary embeds its build identity (`X.<odd>.YYYYMMDD+g<sha>` for nightlies,
`X.Y.Z` for stable release commits) plus the full commit hash in logs and crash
reports. Match crash logs to releases by the commit hash; the release notes state the hash.

## Tier 3 — Stable release (manual, even minor)

Every step that tags or publishes needs the maintainer's explicit approval first.

1. Freeze: stop merging features; the last nightlies of the freeze are the RCs.
2. When a nightly is judged good — its ecosystem run shows no new
   failure: every job green, a job whose failures the project already knows
   (its `known` issues) green too — dispatch its run against clangd and
   read its perf tables:
   `gh workflow run ecosystem.yml --ref main -f run=<its CI run> -f clangd=true`
   (the ecosystem run reads the CI run's `build-*` artifacts, which live three days:
   for an older nightly, rerun its main workflow first).
3. Bump `VERSION` to `X.Y.Z` in a dedicated release commit on `main` and wait
   for its `main` workflow run to finish green (its packaged binaries now report
   `clice version X.Y.Z`, which `publish-clice.yml` enforces before uploading;
   subsequent commits on `main` automatically resume `X.<odd>.YYYYMMDD+g<sha>`
   without needing a revert commit).
4. Write the release notes into a draft release of the tag on the GitHub
   release page (the download table format from the nightly notes is a
   good template): the promote path publishes the release as soon as every
   archive is attached, so notes written after the tag come too late. Then
   tag that release commit:
   `git tag vX.Y.Z <commit> && git push origin vX.Y.Z`.
   The tag push runs the release path of `main.yml`, which promotes the
   already-tested packages from that commit's green CI run and publishes the
   extensions (Marketplace and Open VSX, without the pre-release flag). The promote path
   creates the GitHub release as a draft if none exists, and publishes it
   once every platform archive is attached; it refuses a release that is
   already published. Package artifacts
   expire 30 days after the CI run, so the tagged commit's run must be
   less than a month old — for an older commit, rerun its main workflow
   first to regenerate the packages.
5. Verify: assets present (8 packages + 8 symbol archives + 8 vsix),
   Marketplace and Open VSX show the new stable version.

## Plumbing changes

There is no separate dry run: packaging runs on every CI build (the
platforms of `test.yml` that package build `//:package` and `//:symbols`) and the vsix
path runs as `instant-vscode`, so release plumbing is exercised by every
code-touching PR. Only the promote/upload glue (`publish-clice.yml`,
nightly orchestration) is release-time-only.

## Crash log support

Ask the user for the log (the crashed process's `.log` from the session
directory, printed at startup in the editor's clice output panel; by
default `.clice/logs/<session>/` in the project, under `logging_dir` when
the settings name one). The crash section starts with `clice <version>
<target>` and the link to the commit's source —
download that release's `*.symbols.tar.xz` (`.zip` for Windows; GSYM) and run:

```bash
node tools/release/symbolize.ts crash.log --symbols clice.gsym
```

Every CI platform that packages runs this path on its own package: the package's clice
crashes on purpose and its trace symbolizes against the symbol package
(`tools/release/crash_symbols.ts`).

For core-dump-level debugging, fetch the full DWARF from the `debug-info-*`
artifact of the main CI run that built the release (90-day retention; find
it via the commit hash in the release notes). If the log predates the
version line or the release was pruned, symbolization is not possible — ask
the user to reproduce on a current nightly.
