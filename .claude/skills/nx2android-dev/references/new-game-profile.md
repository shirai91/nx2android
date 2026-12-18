# Adding a game profile

A profile is data only: `nxnative/dm/games/<base game's title ID>/` with upstream's `game.tsv` and shader tables (`shader_map.tsv` + `.conflicts.tsv`, `shader_facts.tsv`, `shader_pairs.tsv`, `pso_manifest.tsv`, `bf_want.tsv`), an optional `patches.py`, and nx2android's `android.tsv`. Upstream's key reference is `nxnative/dm/games/README.md`; Android keys are in docs/ARCHITECTURE.md "Game profiles on Android". Viractal (`0100FD501F95A000`) was brought up this way and is the worked example.

## 0. Can it be ported at all?

Run `python -m porter inspect "<game folder>"`. The port refuses:
- a game whose `main` renders with Vulkan or OpenGL (the Android host replays NVN only);
- one whose shaders need a step upstream runs by booting the game on a Mac (PKZ archives). GLSLC captures, Oodle archives, Unreal shader archives and Unreal paks with inline shaders (profile key `ue_legacy_decode device`; a provisional profile needs no key, the repository's does) are made on the Android device instead (docs/ARCHITECTURE.md), so those ports need adb and the device.
- a 32-bit (AArch32) game without a profile. With one (`arch 32` in game.tsv) its code is translated to 64-bit: docs/ARCHITECTURE.md, "32-bit games"; start from `010051D00E3A4000` (Rune Factory 4 Special).

The game folder for any port, test or check is `.gamedump/<App>/` in the main checkout (git-ignored; `<App>` is the APK's name, e.g. `HadesII`), also from a worktree, and never a folder elsewhere on the PC: hard-link the downloaded NSP / NSZ / XCI files into it (`ln`, no copy; the downloads must be on the repo's volume, and `CLAUDE.local.md` names their folder; porter decompresses NSZ and XCZ itself), and never write into the downloaded game's folder. The port's `_build`/`_survey` folders, APK and data pack then land there too, and the folder is deleted when the work is done (§5). If the game has an iOS profile in `dm/games/` (52 do), its constants are already proven: start from it.

## 1. Experimental port

```
python -m porter port "<game folder>" --experimental --debug -k <prod.keys>
```

- No profile: upstream's survey writes `<game folder>/<id>_survey/survey.md` (modules, build IDs, SDK, engine markers, RomFS containers, rewrite-site census, imports vs host hooks) and a provisional profile guessed from the files.
- iOS-only profile: it is copied.
- Either way the profile lands in `<game folder>/<id>_build/profile/<id>/` with an `android.tsv` of status `experimental`, found by every tool through `DM_GAMES_DIR`. Nothing in the repository changes yet.
- Read survey.md before going further, and the stage logs in `<id>_build/logs/` when a stage fails.

Then install it under a test package (ask the user first) and follow [device-loop.md](device-loop.md):

```
python -m porter port "<game folder>" --experimental --debug --install --package org.nx2a.<short>.test --device <serial>
```

## 2. Bring it up

Iterate: read `log.txt`, find the first `[RED]` line or crash, fix, port again (only changed stages rerun). Typical first failures and where they are fixed:

| Symptom | Where |
|---|---|
| A stub named in a `[RED]` line (an SDK / NVN function the host lacks) | Implement it in the core by its semantics (`dm/host/hle_*.c`, `dm/gfx/nvn/hle_nvn.c`) — see [core-changes.md](core-changes.md) |
| `program shader … is not in the bundle` / shaders failing to translate | The shader split's readers (`dm/gfx/tools/shader_split.py`, `unityfs.py` …) or the translator (`dm/gfx/tools/dmsh_xlate`, `dm/third_party/ryujinx`) |
| Wrong rendering | The Vulkan backend `dm/android/gfx_vk_*.c`; diagnostics in [device-loop.md](device-loop.md) |
| Crash in the game's own code on one build | Upstream's bring-up catalogue `nxnative/docs/agents/03-bringup.md`; a per-build cut in the profile's `patches.py` only when no general rule fits |
| Memory / address-space layout | `game.tsv` keys (upstream README), checked against the survey |

Upstream's agent guide (`nxnative/docs/agents/`: 01-extract, 02-survey, 03-bringup, 04-graphics, 05-debugging) is written for the Mac host but its failure catalogue and survey method apply; the Mac-only steps (lldb, the Mac host, Metal) do not run here.

Play past the title into real gameplay before calling it more than `boots`: Viractal's first two "soft-locks" were the game's own responses to wrong inputs, and its name entry needed a core feature (the overlay keyboard).

## 3. Move the profile into the repository

When the game boots on the device:

1. Copy the profile files (not the build folder's other contents) into `nxnative/dm/games/<id>/`: `game.tsv`, `shader_map.tsv`, `shader_map.tsv.conflicts.tsv`, `shader_facts.tsv`, `shader_pairs.tsv`, `pso_manifest.tsv`, `bf_want.tsv` (and `patches.py` if one was written).
2. Check `game.tsv` by hand against survey.md (the survey's values are guesses where the README says so); scrub any local path from its comments.
3. Write `android.tsv`: a comment header (game, engine, SDK, what was tested on which device and date, known gaps), then rows. Only these keys exist:
   ```
   status       playable | boots | experimental
   tested       <version> <device>
   package      org.nx2a.<name>            (default org.nx2a.t<title id>)
   orientation  landscape | any
   requires     bcn                        (BC textures; the installer checks)
   setting      overlay=1 / rumble=1 / docked=0   (pause-menu defaults → settings.txt)
   env          KEY=VALUE                  (a host switch the game needs → env.txt)
   overlay      <control> <x> <y> [<r>]    (moves one control of dm/android/overlay_default.tsv)
   ```
   `android.tsv` is not part of the shader keys: editing it re-translates nothing.
4. Port again without `--experimental`; it must reuse or rebuild cleanly from the repository profile.

**Shader tables after a reader or translator fix.** For a profile in `dm/games`, the split refuses when the tables it makes differ from the profile's ("the split shader tables differ from game profile …"), so a change that finds more shaders stops the next port. The new tables are left in `<id>_build/shader/pkg.partial/tables/`: diff them against the profile's (more rows, none lost, the shaders that were missing now present), copy the three tables in, port again. Check the same for every other profile the change could touch (port NEO too).

## 4. Playable

- Play it on the device: title, menus, gameplay, a save, the pause menu, the on-screen gamepad, a controller if the game uses one, text entry if it asks for names, a few minutes of steady frame rate (`[perf]` lines) and no new `[RED]` lines.
- Set `status playable` and `tested <version> <device>`; update the header comment, and give the game its place in README.md's Games list with `readme_image` and `readme_tag` rows in `android.tsv` (`readme_name` when the list names it otherwise than `game.tsv`), then run `python docs/gen_tables.py`: it writes the list (the picture and a link to the game's page, nothing more), the checklist's marks and count, and the game's page `nxnative/dm/games/<title ID>/README.md`, started from docs/GAME_README_TEMPLATE.md, with its facts block (status, tested version and device, Vulkan driver, needs, what the profile sets) made from `android.tsv`. Never edit the list or the facts block by hand. Its picture is a gameplay frame captured on the device while porting, saved as a 1280x720 JPEG in docs/images/: a frame shot (`DM_VK_SHOTS=1`, the switch-android-port skill's `frame_shots.sh`) or the last pass of a pass dump, so the on-screen gamepad is not in it (a game whose window origin is bottom-up, like Celeste, comes out upside down: flip it). Never the game's icon or an image from the internet.
- Write the page's sections by hand, for players, from what you saw on the device; replace every `TODO:` line (the check fails while one is left, or a section is missing):
  - **Game version**: the update tested (`update 1.10`, `base game 1.0.0`), and other updates known to work or fail.
  - **Frame rate**: what it holds and where it dips (`60 fps (30 on Switch)`, `30 fps (as on Switch)`, `60 fps, dips to 40 in the city`).
  - **Tested devices**: one table row for each device and driver tried (device, GPU, Vulkan driver, game version, nx2android version, result). A contributor's device check adds a row.
  - **Options**: the porter options to set (`--vulkan-driver`, `--firmware`, `--language`, the GUI's fields) and the best in-game or pause menu settings; "None: the default options work." when there are none.
  - **Quirks and known issues**: what does not work or differs from the Switch, and how to get past it; "None known." when there are none.
  Add other sections below them when the game needs more (a test route, touch controls, porting notes for developers). The long porting log stays in the `android.tsv` comment header.
- `readme_tag` is the nx2android version the game was tested on (`v0.1.3`). A port on the development checkout takes the next release's version: the patch after the latest tag if `main` has only new games and bug fixes since it, else the next minor (docs/DEVELOPMENT_GUIDE.md, Releases and version numbers). This is not the profile's `tested <version> <device>`, which names the game's update.
- In docs/PORT_CHECKLIST.md, drop the game's "profile here" / "upstream profile" note (add its line in alphabetical order if it is not listed); `python docs/gen_tables.py` ticks it (it has an `android.tsv`) and recounts the `N / M ported` line. Both docs go in the profile's commit; a port is not done until both show it.
- Run `python -m unittest discover tests`; uninstall the test app; commit when asked.

## 5. Clean up

Dumps and ports are large. Once the port is committed and the test app uninstalled, delete `.gamedump/<App>/`: first check that each dump file in it has a link count of 2 or more (Linux `stat -c '%h %n' <file>`, macOS `stat -f '%l %N' <file>`, Windows `fsutil hardlink list <file>`), so the downloaded copy remains; a file with one link is the only copy, so stop and ask. Keep a folder that other work still uses, and say so. A test or check that is not a port ends the same way.
