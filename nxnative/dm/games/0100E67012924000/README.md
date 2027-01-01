<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# The Witcher 3: Wild Hunt

![The Witcher 3: Wild Hunt](../../../../docs/images/the-witcher-3-wild-hunt.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100E67012924000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v262144 Poco F5 (SM7475, Adreno 725, Turnip 27.0.0-devel, Vulkan 1.4, Android 17) |
| App package | `org.nx2a.witcher3` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_CPU_ARRAY_FIRST_USE=1` | 1 = an uncompressed 2D array texture with no flags (never rendered into) is uploaded from its storage at first use |
| `DM_VK_PKG_COMPRESSED_REFRESH=1` | 1 = a block-compressed texture filled from guest memory is uploaded again when its pages are written, also after a copy wrote its image |
| `DM_VK_TESSELLATION=1` | 1 = a patch-list draw gets its hull and domain stages and a tessellation pipeline; 0 = it is drawn as before, without them |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- US base game `0100E67012924000`, update `4.04b` (`v262144`), ported together with its DLCs (the free DLCs, Hearts of Stone and Blood and Wine). Only the base game's prologue and Novigrad were played: no DLC area was tested.
- Other updates were not run.

## Frame rate

- 30 to 40 fps (docked; 30 fps on the Switch) on the Poco F5, in the prologue and in Novigrad by day and at night.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Poco F5 (SM7475, Android 17) | Adreno 725 | Turnip 27.0.0-devel | 4.04b (`v262144`) | `v0.5.1` | playable: the prologue, Novigrad by day and night, around 30 minutes at 30 to 40 fps (docked), no visual fault seen |

## Options

- None: the default options work. The profile selects the Turnip driver and sets three env rows (see above).

## Quirks and known issues

- **Qualcomm system driver:** with the phone's own Qualcomm Vulkan driver the image is overexposed and the lighting is wrong, so the profile selects the Turnip driver (`vulkan_driver turnip`). This was seen only on a Poco F5 (Adreno 725); the system driver of another phone may behave differently. The cause was not found.
- **One texture is never uploaded:** a temporary diagnostic that compared block-compressed textures with their guest memory (29,225 checks in a 10 minute run) flagged the same texture three times. It stays all zero after its first use: its pages were never marked written and it was never uploaded. Which texture it is, and whether the game draws it, was not looked at; nothing wrong was seen in play.
