<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Xenoblade Chronicles X: Definitive Edition

![Xenoblade Chronicles X: Definitive Edition](../../../../docs/images/xenoblade-chronicles-x-definitive-edition.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100453019AA8000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | 1.0.1 Lenovo Legion Y700 TB321FU (Snapdragon 8 Gen 3, Adreno 750, Android 16, Turnip 26.2.3) |
| App package | `org.nx2a.xenobladechroniclesx` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update **1.0.1** (v65536, SDK 19.3.2), the version the cartridge image carries; its main (`3f2425864cf22684`) and sdk (`cff74470477c5fc65bb2538fd4a72441`) are the builds this profile registers.

## Frame rate

- About **30 fps** in Starfall Basin at docked 1920x1080 on the Y700 with Turnip (frame p50 33.2 ms, GPU busy about 7.5 ms over 300-frame windows). The game keeps its own two-vsync 30 fps simulation step: the profile's 60 target only sets the host's pacing in this fork, so the launcher's 30 / 60 choice does not change the rate yet.
- First-use pipeline builds hitch while the game's draws reach them.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB321FU) | Adreno 750 | Turnip 26.2.3 (packed by the profile) | 1.0.1 | `v0.5.0` | boots and plays: the title, a new game with avatar creation, the opening movies, Starfall Basin with Elma (movement and camera), zh-Hans text; saving, Continue and combat |

## Options

- None to set: the profile packs Turnip (`vulkan_driver turnip`, tested with 26.2.3). `--vulkan-driver system` keeps the device's Adreno driver, which flickers the near grass (see below).
- Only docked 1920x1080 is tested; handheld 1280x720 is not.

## Quirks and known issues

- Turnip is required for steady grass. On the Y700's Adreno system driver the near grass flickered in and out while the camera held still: its low-resolution Z keeps depth from before a command-buffer cut, so draws tested behind it vanish. Uncut draws did not change it; Turnip 26.2.3 draws the grass steadily.
- Saving, Continue and combat are tested. The field menu, later areas and handheld mode are not tested yet.
- The shader tables cover the Maxwell controls (12,435 keys). NVN2 controls in the same archive containers are not read by the split yet; the tested scenes ask only for Maxwell keys.