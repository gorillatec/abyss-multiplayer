# Enemy-caused player deaths

Run the catalog check against the `exports/catalog` directory from the retail MadeInAbyssDataToolkit export.

```powershell
py tests/player-death-scenes/check_catalog.py "<toolkit exports>/catalog"
```

The fixture covers all 32 rows of the cooked `DT_EnemyGameoverInfo`, including enemy and map variants. The check verifies all 29 enemy IDs, the 17 named LevelSequence exports, the stock `CommonGameover` lookup and its generic-death fallback, and the Valley Croaker branch for Map 18. [Exact route and sequence inventory](routes.csv)

| Enemy | Stock IDs | Copied-save encounter to check |
| --- | --- | --- |
| Tachikanata | 1020, 1021, 1022 | Base on Map 6, Azure on Map 12, Ancestor on Map 26 |
| Amakagame | 1030 | Stock Map 23 encounter and its gimmick sequence |
| Horncrier | 1040, 1041, 1042 | Base on Map 2, Ancestor on Map 11, Subspecies on Map 33 |
| Hammerbeak | 1050 | Map 3 |
| Silkfang | 1070, 1071 | Each stock variant in its encounter |
| Ottobas | 1090, 1091 | Both variants on Map 18 |
| Corpse-Weeper | 1100 | Map 10, direct fatal talon hit |
| Crimson Splitjaw | 1110 | Map 8 |
| Orb Piercer | 1140 | Map 30 |
| Giant-hammerbeak | 1160 | Map 14 |
| Valley Croaker | 1190, 1191, 1192 | Map 18 for the second sequence. Maps 19 or 20 for the first when that variant occurs there. |
| Head-tail | 1260, 1261 | Base on Map 32, Subspecies on Map 39 |
| Bondrewd | 1660 | Stock Map 49 story encounter |
| Detchuanga | 1670 | Stock Map 46 story encounter |
| Tiare | 1680 | Stock Map 50 story encounter |
| Foreign Cave Raider | 1690–1730 | Each stock Cave Raider encounter |

Use matching builds and copied saves. For each encounter, compare one verified direct fatal hit on the map owner with one on a synced viewer. Check for the same stock scene, a single game-over menu, and a normal Retry. If the map supports delegated enemy simulation, repeat with a guest owning it. Compare a Corpse-Weeper pickup followed by a fatal fall with a fatal talon hit so the environmental death and the enemy-authored scene each exercise their stock route.

The catalog check exercises the cooked assets and the director's selection data. Record live results separately for each enemy, encounter, and peer role.
