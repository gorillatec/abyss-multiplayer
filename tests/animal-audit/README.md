# Animal replication audit

[animals.csv](animals.csv) lists the stock definitions and variants found in the effective retail data. It distinguishes enemy fauna, fish, ambient fauna, and adjacent non-animal entries. Variants can share a mesh or an English name. Retail status records the evidence for a placement or reference, including definitions whose presence in playable gameplay could not be established.

The mod sends asset references in its session packets. The game loads the matching files from each client's retail archives. The audit verifies the exact cooked object name and class, then sends the reference through the production Session encoder and decoder. Each packet case also checks a guest on another map.

## Recorded result

The audit used the effective stock Steam base and patch data. The initial run at `6c7dbd1` passed 2,626 of 2,661 cases. The rerun uses the same case and file inventories, with matching SHA-256 hashes for both lists.

| Check | Result |
| --- | --- |
| Inventory | 133 rows covering 100 monster-table IDs, 17 fish IDs, and decorative fauna. The animal subset contains 59 enemy fauna IDs, 17 fish IDs (8 shared body meshes), one separately authored Amakagame ID, and four unnumbered ambient entries. |
| Stock packages | 6,877 distinct effective package files associated with the inventory and the authored references. Every reference included in the packet cases resolved to an exact cooked export. |
| Client files | SHA-256 and byte counts for both full stock archives match the catalogue from the desktop and from inside the guest's Sandboxie box. [Archive results](archive-results.tsv) |
| Production packet tests | All 2,661 passed, including all 64 mapped enemy body cases, 17 fish fillet cases, 2,149 animation cases, and 431 sound bank, blood, and impact cases. Four enemy fauna IDs had no separately verified body or actor to test. |
| Fixed references | The Rare Man-toyer's cooked body has differing package and export capitalization and inherits Man-toyer clips. Blue and Purple Swarm-shockers can use verified Orange clips, and the stock Crimson Splitjaw and Stingerhead clips with hyphenated names pass validation. |

The [per-animal results](animal-results.csv) record eligible packet coverage, material overrides, and the scope of the fish lane.

## Run

Run the checked-in regression suites from the repository root.

```powershell
cmake -S tests/session -B tests/temp/session-build -G "Visual Studio 17 2022" -A x64
cmake --build tests/temp/session-build --config Release
ctest --test-dir tests/temp/session-build -C Release --output-on-failure
```

The one-time retail audit harness and its generated fixtures are local under `tests/temp/animal-audit/`. It reads the effective Made in Abyss Data Toolkit catalogue and produces the following files.

| Result file | What it shows |
| --- | --- |
| `animal-results.csv` | Per-variant summary of mesh, animation, and authored cosmetic packet tests. |
| `packet-results.tsv` | Result of each real reference sent through the production codec. |
| `packaged-files.tsv` | Effective stock files, including companion package payload files, for the identified creature families and authored references. |
| `missing-packages.tsv` and `unverified-objects.tsv` | References whose effective package or exact cooked export could not be verified. |

Family animation cases establish whether the wire accepts a cooked sequence for that mesh. Authored cases use cooked Blueprint defaults and verified inherited references. Host capture of individual spawns and guest playback require the live checks below.

## Production gaps found during the audit

| Area | Current behavior |
| --- | --- |
| Stock spawn admission | The ordinary enemy path checks native spawner provenance. Cooked stock placements use special spawner classes outside that path for Crimson Splitjaw, Madokajack, Amaranthine-deceptor, Stingerhead, Rock-licker, End-jumper, and Octoliar. The reviewed Valley Croaker table spawners use a different stock table from the admitted Chou table. The exact known Silkfang and Vine-stopper adapters stay scoped to their verified encounters. [Spawner rules](../../src/guest_enemy_view.inc) · [Host capture](../../src/game_bridge.cpp) |
| Amakagame | Its audited Map 23 forms are authored as a stock gimmick. The ordinary enemy roster starts from the game's enemy actor class. |
| Fish | Seventeen stock fish definitions share eight cooked mesh packages. The fish packet covers the host's grounded fillet pickup. Swimming fish have no capture path in the current mod. [Stock fish paths](../../src/types.hpp) · [Native fillet adapter](../../src/shared_pickup_fish.inc) |
| Variant materials | The enemy packet includes the dedicated Chou selector. Other cooked component overrides, such as those on Azure and Ancestor Tachikanata, can be present on disk while the guest draws the shared mesh defaults. Each reported override is listed with its animal. [Enemy packet fields](../../src/types.hpp) · [Guest appearance](../../src/game_bridge.cpp) |
| Idle fallback | When no compatible action is active, the guest tries the conventional stock idle clip name. Examples of different authored names include the Man-toyer loop, Sakawatari's hover idle, and the Footing-slicer's A/B idles. The existence of those assets and a passing wire test leave this fallback gap unresolved. |

## Live verification

The archived public-matchmaking test at commit `84c7f65` recorded nine identical Man-toyer roster IDs in the desktop publish log and the Sandboxie display log. That checks one animal in one earlier Map 01 session. The per-animal spreadsheet marks fresh live coverage separately.

- Use matching builds and copied saves. In the same campaign and map, approach the documented stock placement as a guest and observe the host's spawn, body, movement, attack, hit effects, and death on both clients.
- Repeat after streaming out and after rejoining. Test the native habitat and timing of each encounter. For fish, observe a host catch become a shared fillet pickup. Note swimming-fish behavior separately.
- Keep the authored class, map, spawner, and exact mod commit with the evidence. Older multiplayer logs identify only a few creature families by name.
