# Creature and map checks

Results through v0.1.133. The mod sends IDs, positions and asset references. Each computer plays its own installed game assets.

| File | What to look up |
| --- | --- |
| [Creatures](animals.csv) | 133 definitions and variants, including the 100 monster-table IDs, 17 fish IDs and unnumbered wildlife. |
| [Maps](map-summary.csv) | 69 map records, including maps with no placed spawners. |
| [Spawners](map-spawners.csv) | All 1,072 placed spawners found across 2,522 packaged worlds and sublevels. Filter by map, creature or authority. |
| [Combat](combat.csv) | Attack tasks, targeting rules, possible status effects, death animations and simulated guest hits. |
| [Animation, effects and sound](cue-results.csv) | Sequence and montage counts, particle attachments, sound-bank lookups and unsupported cues. |
| [Packet results](animal-results.csv) | Mesh, animation, impact, sound-bank and death references sent through the actual session code. |
| [Archive comparison](archive-results.tsv) | Earlier desktop and Sandboxie archive checks. |

## Sharing rules

The 716 ordinary placements use the normal multiplayer path. For 174 placements, the game chooses what to spawn and the map owner shares the living creature. Five encounters have dedicated rules. Those counts exclude the 89 fishing spawners and 10 Explorer event spawners. Of the 78 local placements, 63 are in excluded sublevels, four have quick-time event locations, one has its own event callback and 10 are templates.

Crimson Splitjaw uses three stock placements on Jumping Rock (08) and three in Updraft Wasteland (20). The owner can share these without forcing a spawn. The scripted versions on Maps 02 and 26 stay local. The map owner checks a guest's reach at the animated body, since the head and tail can be far from the center.

## In-game checks

The tests used disposable copies of two saves. Each game ran an offline check with a simulated peer. The logs record which actors the engine actually created. A matching model or a replayed clip alone cannot establish that two Steam players can fight the same enemy.

The [original field checks](field-coverage.csv) cover 45 Deep maps and 41 visits from alternate entrances in v0.1.129. Follow-up checks brought the total to **56 of 63** classes with a matching replica at a supported placement. Silkfang, Stingerhead, the blue Valley Croaker, Strength-sucker, the green and red Vine-blasters, and Ozen still need field confirmation.

### v0.1.133 Crimson Splitjaw

On Maps 08 and 20, a simulated guest entered the territory while the host stayed outside. The stock audio plugin confirmed battle track 36 on both the owner and viewer. Leaving restored tracks 15 and 17 respectively. The guest dealt 25 damage on both maps. All 1,294 sampled viewer frames matched the owner's body mesh.

Both copies also replayed 22 clips. Each started 21 particle bursts, six timed emitters and nine camera shakes. Of 33 sound markers, 32 have a stock sound wave. The remaining damage cue has none assigned. The creature's Blueprint spawns two collision helpers. No projectile attack was found. Live Steam timing and audible playback still need a playtest.

### v0.1.130 follow-up

- **Horncriers** on Maps 09, 11 and 38 took damage from 17 of 17 simulated guest strikes, up from 12 of 17. Each strike returned a receipt. Both profiles played one sensing ring and five sound cues per Observe clip for each variant.
- **Valley Croakers** on Map 20 showed no duplicate in 151 samples of 11 Jumper and Extreme appearances. The first run showed duplicates in 99 of 162 samples. Both profiles replayed entry and exit on all three variants. No blue Croaker spawned naturally during these checks.
- **Vine-stopper** on Map 08 hit the guest four times, lost the target on exit and hit the same guest three more times after reentry. No Horncrier appeared alongside it.
- **Ottobas, Orb Piercer and Head-tail** now share existing roaming actors at 13 placements. Eight actors across Maps 18, 30, 32, 33, 38, 39 and 40 matched their replicas and resumed stock control afterward. One additional Map 38 visit produced no Rock Orb Piercer. Special attacks, finishers and active quick-time sequences were outside this check.

### Earlier in-game checks

- [First diagnostic pass](field-maps.csv) and [alternate visits](field-alternate.csv) record captures and visible replicas separately. Four native crabs were still active beside their replicas on the first pass. After checking the stock sleep states, repeat checks on Maps 41, 46 and 47 found no active duplicates. The repeat visit to Map 14 displayed all 29 enemies.
- [Display checks](display-results.csv) cover 109 bodies on each profile. The local session receiver displayed 79 moving enemy bodies and 17 grounded fish fillets. Another 13 were inert models only. All 79 sampled animations advanced, including 73 attack clips. Native audio started for 77 selections and particle bursts for 58. Only count a cue when its selected clip actually contains it.
- Splitjaw appeared in both map tests. In two separate Map 20 checks a simulated guest dealt 25 native damage, taking HP from 7,200 to 7,175. Both runs confirmed the hit and guest selection. One measured 100 damage back. A full fight between two Steam accounts still needs testing.

## Packet checks and remaining gaps

- All 2,972 reference cases passed, including 2,387 animations and 489 authored sound, impact, blood and death references. The tests also check a viewer on another map. The count includes separate cases for variants that reuse an asset.
- The 74 simulated combat cases cover 64 animal variants, nine plants and Deep Ozen. Two guests sent melee intents and received private confirmations. The cases also checked 205 targeted damage events and the transition to death and removal. These tests do not run the game's AI or collision.
- Among enemy fauna, 19 variants have no matching guest-targeting rule. A matching rule doesn't prove the stock AI will target a guest. Normal damage messages do not include the stock attack's ailment or fracture outcome.
- In the animal families, 704 of 711 one-shot particle markers have a matching socket or use the component origin. Seven sockets remain unresolved. Of 326 distinct sound-bank selections, 270 reach a stock wave. The timed emitter reader recognizes 56 sequence markers. Story restrictions still apply. The 70 trail markers, montage-only cues and direct Blueprint effects need separate handling. Counts by family can overlap between variants.
- The four fauna IDs without a verified playable body are 1071, 1091, 1274 and 1351. The fish cases cover fillets on the ground. Swimming fish are local. The [fish census](field-fish.csv) verified the stock configuration of all 17 species across 88 of 89 fishing placements. Eight swimming species were observed directly. The mod sends the stock size and a material selector for shared meshes. It does not send material files.

## Reproduce

Run in an x64 Visual Studio 2022 developer shell with Python 3.10 or newer. Start at the repository root. The first command checks the saved placement rows without a game installation.

```powershell
python tests/animal-audit/map-audit.py --check
cmake -S tests/animal-audit -B tests/temp/creature-checks -G "Visual Studio 17 2022" -A x64
cmake --build tests/temp/creature-checks --config Release
```

The committed tables and `--check` command work without archived development logs. Full regeneration requires a matching local retail extraction and exporter output; those game files and the original observation archives are not distributed here. Historical run labels in the CSVs identify provenance, not downloadable prerequisites.

To regenerate the reports, set `$outputs` to the folder containing MadeInAbyssModdingKit and MadeInAbyssDataToolkit. Set `$cooked` to the CueExporter parse folder containing MadeInAbyss-BSFD. Use the effective retail packages for Core, Enemies, Fishes, affected map sublevels, stock skeletons and sound banks. The SDK and extracted game files stay local.

```powershell
$game = "$cooked/MadeInAbyss-BSFD/Content/MadeInAbyss"
$catalog = "$outputs/MadeInAbyssDataToolkit/exports/catalog"
$bin = "tests/temp/creature-checks/Release"
$detail = "tests/temp/creature-results"
python tests/animal-audit/map-audit.py --outputs $outputs --cooked $game
python tests/animal-audit/cue_audit.py --catalog $catalog --cooked $cooked --details $detail
python tests/animal-audit/build_cases.py --catalog $catalog --native-references "$detail/native-references.tsv" --output $detail --runner "$bin/roundtrip.exe"
python tests/animal-audit/combat.py $game "$outputs/MadeInAbyssModdingKit" "$bin/combat.exe"
```

Review the regenerated packet summary in `$detail/animal-results.csv` before replacing the checked-in copy. See [the manual tests](../manual.md) for the remaining gameplay checks.
