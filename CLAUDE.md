# Rules for Claude in this repository

The skills in `.claude/skills/` (nx2android-dev, switch-android-port) hold the full guide. These rules hold in every session, with or without a skill, on Windows, macOS and Linux. Facts about one PC (its download folder, OS quirks, device) go in a git-ignored `CLAUDE.local.md` beside this file, which Claude Code also reads; nothing here depends on one PC.

## Game files go only in `.gamedump/`

- Every port, test, check or bundle trial uses `.gamedump/<App>/` in the main checkout (git-ignored; `<App>` is the APK's name, e.g. `HadesII`), also from a worktree. Never make a game, bundle or player folder elsewhere on the PC, and never port into a session's scratchpad (under the system temp folder: `%TEMP%\claude\...`, `/tmp/claude-*/...`): a `C:\nx2a-test` folder once kept 263 GB, and old scratchpads 66 GB of ports and pass dumps, that nobody deleted.
- Debug output too big for a few files (pass dumps, frame shots, screen recordings, a port's output) goes in `.gamedump/<App>/` beside the game, and is deleted with it or when the debugging ends.
- Fill it with hard links to the downloaded NSP / NSZ / XCI files (`ln`, no copy; `CLAUDE.local.md` names the download folder). A hard link needs the downloads and the repo on the same volume: if they are not, ask before you copy anything. Never write into the download folders; porter decompresses NSZ and XCZ itself.
- Delete `.gamedump/<App>/` when the work is done (port committed, test app uninstalled). First check that each dump file has 2 or more links (Linux `stat -c '%h %n' <file>`, macOS `stat -f '%l %N' <file>`, Windows `fsutil hardlink list <file>`); a file with one link is the only copy, so ask first. Dumps and ports are large: never leave them behind.
- Before ending a session that made a `.gamedump` folder or wrote more than 1 GB anywhere, say which folders are left and why.

## Worktrees

- Always clean up a worktree after its branch is merged into main: remove the worktree and delete the merged branch (`git branch -d`). A session's own worktree goes when the session is archived; say so before ending the session.
- `tools/` (the NDK, the .NET SDK, platform-tools and `prod.keys`) exists only in the main checkout. It is git-ignored, and porter's config points to it by absolute path, so a worktree needs no copy of it. Never make a symlink, junction or other link to it inside a worktree.
- A link to `tools/` inside a worktree is the main checkout's real folder: a recursive delete of the worktree goes through it and deletes the real files. On 2026-10-31, removing a worktree in Fork deleted the NDK, the .NET SDK and `prod.keys` through a `tools` junction.
- Before you remove a worktree (with git, Fork or any other tool), list its links and remove each link alone, then remove the worktree. Linux and macOS: `find <worktree> -type l`, then `rm <link>` (no `-r`, no trailing `/`). Windows: `Get-ChildItem -Force <worktree> -Recurse -Attributes ReparsePoint`, then `cmd /c rmdir <link>` (no `/s`). Each removes only the link.

## Releases

- Version `0.MINOR.PATCH` in `porter/__init__.py`: a release with only new games and bug fixes (a core `fix(...)` included) raises the patch; any other core change (a feature or a change in behaviour) raises the minor; the major stays 0 (docs/DEVELOPMENT_GUIDE.md, Releases and version numbers).
- A release checks only the games it adds or fixes. Never port or test the older games again for a release, even after a core change; a break found later is fixed in a later patch release. Each game's page (`nxnative/dm/games/<title ID>/README.md`) shows one tag, the highest version it was tested on (the profile's `readme_tag`; `python docs/gen_tables.py` writes it there and the README.md Games list).
- Steps: commit `chore(release): version <x.y.z>`, then an annotated tag `v<x.y.z>` on it, push both, then `gh release create v<x.y.z> --verify-tag --notes-file <notes> --repo shirai91/nx2android`, with no zip.
- Never attach or upload the bundle zips or AppImages by hand. Publishing a release runs `.github/workflows/release-windows.yml`, `release-macos.yml` and `release-linux.yml` (both Linux cpus, x64 and arm64, each as a zip and an AppImage), which build them on GitHub's runners and attach them (`--clobber` replaces a file of the same name). After publishing, watch the three runs and check that all four zips and both AppImages are on the release. For a test build of a branch: `gh workflow run release-windows.yml --ref <branch> --repo shirai91/nx2android` (artifact `nx2android-windows`), likewise `release-linux.yml` (artifacts `nx2android-linux-x64`, `nx2android-linux-arm64`).
- Every `gh` command takes `--repo shirai91/nx2android`: `gh` in this checkout defaults to seedds/nxnative, which is not this project.
- The hook `.claude/hooks/release_guard.py` (`.claude/settings.json`) refuses `gh release create|upload|edit` without that `--repo` or with a zip, and a release tag that is not `v` + the version in `porter/__init__.py`.
