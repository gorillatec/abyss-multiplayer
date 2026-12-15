# Combat catalogue

Use the [runner instructions](README.md) for the live comparison. The three CSV files are the frozen inputs. The runner works without the original development logs or any AI service. To check the tables from the repository root, run `python -I -B tests/combat_test/make_roster.py`.

## Reading the manifest

[roster.csv](roster.csv) records **206 distinct candidate classes** from the installed game. Its `mob` key is a stable CLI name. The class path identifies a variant even when several variants share a numerical ID or mesh. `stock_id` is a creature or character ID. Only `supporter_id` selects a hired party slot.

| Role | Classes | Evidence and limitations |
| --- | ---: | --- |
| Enemy | 86 | Includes nine plant hazards and the named bosses. 59 have a measured actor origin and player position. Only 40 of those selected pairs were within 20 m. |
| NPC | 87 | Includes scripted, seated, talkable and phantom actors. A script reference does not guarantee activation. Two classes have a direct map placement and 85 require script or owner context. |
| Fish | 17 | Keep the individual stock classes even if they use the same model. Only 2070 and 2100 have a recorded shoreline setup, on Map 48. A school can change with distance. |
| Supporter | 14 | Ten have a named supporter ID. Shiggy, Kanoa, Octavio and the generic supporter have no independently verified hire ID. |
| Player | 1 | Uses the controlled pawn. No separate native player bot was identified. |
| Wildlife gimmick | 1 | The two Amakagame body components belong to one actor. |

[sites.csv](sites.csv) contains **1,143 placement and class combinations**. A spawner can have several class choices. The `placement` field identifies the stock spawner, world actor or party start. `authority` classifies that stock route. Multiplayer ownership stays with the host for both request origins. A client request must never decide the class, location or outcome.

- `proof` values beginning with `pair` identify 13 targeted observations over 10 classes. The log suffix identifies the earlier run, profile and line. The two copies used local transport and disposable profiles. These observations provide starting positions only.
- `field` identifies 724 records matched by exact class, native actor, source, profile and visit to earlier field traces. The position is the actor root observed during that visit and can differ from its original spawn location. The player position came from the same census. The camera, terrain, current draw, clearance and threat radius still need to be checked in-game.
- `gate` identifies 15 recorded player starts for companion, player and fish cases. `placement` without a recorded pose accounts for the other 391 rows. No spawn coordinates are guessed from mesh centers. Blank coordinates mean unavailable. Zero is a valid coordinate.
- `spawner_x`, `spawner_y` and `spawner_z` locate the authored spawner. `spawn_x` through `yaw` describe a measured pawn and its selected facing. `yaw_source=face_target` derives facing from the observed player position when the trace did not record actor yaw. Player approach yaw in those traces faces the actor. Unreal resolves each gate by its exact start name. The raw gate rotations may include multiple turns.
- `gap_cm` is the observed separation in Unreal centimeters. Distances over 2,000 cm are marked explicitly in the roster. A position alone cannot establish a successful encounter. Keep absent actors, rejected placements and absent attacks in the failures or unobserved set.
- `mixed_site` selects a different class and placement on the same map, with overlapping authored territory bounds and a second observed pawn within 2,000 cm of the first approach. Candidates within 800 cm and earlier paired observations are preferred. A candidate is a hypothesis for a live test. The runtime must confirm both actors together. The default site has such a candidate for 24 classes.

[exclusions.csv](exclusions.csv) accounts for the remaining **191 source records**. These include 69 base classes, 45 cinematic variants, 30 table rows without a mapped body, 23 controllers or other helpers, 11 proxies, five test actors, four ambient effects, three unconfirmed native parents and the second Amakagame component. Their absence from the actor matrix gives no credit. Effects spawned by a tested entity still belong in its evidence.

## Cases needing a native prerequisite

- Silkfang 1070 and Ozen 1650 depend on encounter gates. Do not bypass QTE or story checks to turn them into ordinary spawns. The other Silkfang class is a scripted variant.
- Stingerhead 1150 had occupied cover in prior checks. Breaking the cover can trigger a defeat sequence.
- Blue Valley Croaker 1190 has no positive count in the verified spawn tables. 1191 and 1192 are distinct classes. The alternate generic 1190 class has no verified independent location.
- Strength-sucker 1202 requires the native raid schedule and ground check. Prior timed observations did not produce an eligible resident.
- The raid Man-toyer, the older Rock-walker class and the generic Croaker need a verified route. Use the primary class keys 1180 and 1240 for their witnessed counterparts. The two Kudara phantom variants need their parent. A scripted Splitjaw and the QTE variant remain separate from 1110.
- The local-only routes include the QTE Splitjaw, Interference Devices 1600–1640, 1651, Bondrewd, Detchuanga, Tiare and the foreign raiders. Preserve campaign and event restrictions. A cue, a nameplate or an enemy mesh is insufficient evidence of independent AI.

## Maintainer rebuild

The catalogue comes from an existing, read-only retail extraction. The input inventory screened 1,573 standalone Blueprint packages, checked cooked class ancestry against the SDK and covered 2,522 level packages. The tables contain identifiers, transforms and observation metadata. No original models, scripts or binaries are needed for validating those CSVs.

Validation uses the committed CSVs alone. To regenerate them, supply compatible exports and observations from your own installation. The original archive stays private. A byte-for-byte rebuild requires matching inputs and run order.

Place a manifest named `combat-evidence.local.json` in `tests/temp`. Paths resolve relative to the manifest. The example uses neutral run labels because the labels appear in the public proof column. Keep personal folder names and account details out of labels.

```json
{
  "inventory": "exports/inventory",
  "actors": "exports/actors.csv",
  "creatures": "exports/creatures",
  "levels": "exports/maps.csv",
  "maps": "exports/cooked/Maps",
  "pivots": "exports/cooked-sites.json",
  "trials": "observations/seeded-trials.csv",
  "field": {"example-kit": "field-a"},
  "paired": ["pair-a"],
  "runs": {"field-a": "observations/field", "pair-a": "observations/pair"}
}
```

The inventory folder provides `inventory.csv`, `event-sites.csv` and `placements.csv`. The creature folder provides `audit.csv` and `placements.csv`. The maps folder contains the cooked JSON packages referenced by the level table.

Map every strict trial's kit to its run label in `field`. List paired labels in observation order. Each paired run supplies `desktop.log` and `guest.log`. A field run needs the profiles used by its strict trials. When a label has no entry in `runs`, it names a folder next to the manifest. Observations without class information require one unambiguous matching placement.

```powershell
python -I -B tests/combat_test/make_roster.py --evidence tests/temp --out tests/temp/combat-roster/rebuild
```

Verify changes against a fresh extraction before replacing any CSV. If a game update changes this catalogue, start a new comparison series so all revisions use identical inputs.
