# Combat comparison

The runner drives the installed game's stock AI in disposable copies. The single-player reference has no network session. Each multiplayer test has two real game processes connected through the mod’s `Session` and game bridge on a local named pipe. The host owns the enemy simulation. A client can request a case but cannot choose the class, transform, HP loss or target through that request. A change of map authority ends the test as incomplete.

The runner and comparator are ordinary programs. No AI service runs in the test path. The separate critic reviews the saved files after a round. The [combat repair plan](PLAN.md) summarizes the first four rounds and the next checks.

## Setup

1. Use Windows 11 x64, Python 3.12 or later, the supported Steam build, and the flat UE4SS 4.0.0 installation. Configure the [main CMake build](../../CONTRIBUTING.md) once. The test CMake project reuses its include paths, generated headers and import library. No packaged multiplayer DLL is needed.
2. Copy the example below to `tests/combat_test/local.json`. The game and scratch folder must be on the same volume. The directory containing `active-test.lock` must already exist. Point other game tests at that same lock.
3. Under your private fixture directory create `SaveGames` and `GuestSaveGames`. Each must contain copies of `Slot00.sav`, `Slot04.sav`, `System.sav` and a working multiplayer Deep save at Map 20 named `AbyssMP_123456_654321_112233.sav`. Use the same four files in both folders for a controlled comparison. The runner makes another copy of the test character before loading. Never use the live save folder as a fixture or commit private saves.
4. Close interactive games before testing. The launcher refuses an occupied game slot, a clipped pointer, conflicting binaries or an unavailable audio device. It checks the foreground window, app audio route and save hashes. It never switches to the test desktop. It uses hard links for the two stock content archives, so leave the game installation unchanged during testing.

```json
{
  "game": "C:/path/to/SteamLibrary/steamapps/common/MadeInAbyss-BSFD",
  "originals": "C:/path/to/original/Saved/SaveGames",
  "fixtures": "C:/path/to/CombatFixtures",
  "reference": "C:/path/to/AbyssMultiplayer/build",
  "lock": "C:/path/to/GameTests/active-test.lock"
}
```

Replace every `C:/path/to` placeholder with your own location. Keep `local.json` untracked (it is ignored). If `audio_device` is omitted or empty, the runner pins the current Windows multimedia playback default for the duration of the run. To use another endpoint, set `audio_device` to an unambiguous active device name or full endpoint ID in your local configuration. Only disposable game processes are routed; system defaults and volume remain unchanged.

The optional `scratch` key overrides `tests/combat_test/results/.scratch`. The optional `pacing_dll` points at a verified frame-pacing helper. The game, loader and layout fingerprints in `launch.py` identify tested builds. A locally reviewed UE4SS configuration can be pinned with `settings_sha256`. This does not relax the executable or DLL checks.

## Paired combat test

After setup, run these commands from the repository root. The script builds a test-only driver, launches the copied pair, waits for completion, compares the two recordings and closes the copies. No model or AI service is involved.

| Purpose | Command |
| --- | --- |
| List enemies and supported layouts | `python -B tests/combat_test/arena.py --list` |
| Fire Mountain-spinner, first without companions and then with one per player | `python -B tests/combat_test/arena.py --enemy 1281` |
| Ten random enemies with the same two tests, 15 seconds each | `python -B tests/combat_test/arena.py --qty 10` |
| Every catalogue enemy across four layouts on one game pair | `python -B tests/combat_test/arena.py --all -m "separate,companion,join,join-companion"` |
| Select modes and change the active time to 25 seconds | `python -B tests/combat_test/arena.py -e 1281 -m "companion, join, separate" -t 25` |
| Watch both views during combat | `python -B tests/combat_test/arena.py -e 1281 --show` |
| Record the paired encounters in the background | `python -B tests/combat_test/arena.py -e 1281 --record` |
| Preview a repeatable draw without launching | `python -B tests/combat_test/arena.py -q 10 --seed 216 --plan-only` |

Use `-m` for a comma-separated list of independent tests. The default is `separate,companion`.

- `separate` gives each player a different instance of the same enemy on one map.
- `companion` repeats the separated setup with Jiruo on the host and Tiare on the guest.
- `join` puts both players against one shared enemy.
- `join-companion` puts Jiruo and Tiare against one shared enemy.

`-t` or `--seconds` sets the active interval from 3 to 180 seconds, excluding setup. The same two game processes handle successive creatures and modes. Each test resets the network session, loads a new copy of the seed save, travels to the selected map and checks the new pawn and encounter before combat. The script flags observed starting conditions. The default batch holds up to 256 tests, enough for the current roster. For shorter collection intervals use `--batch 10`. For a fresh pair every time use `--batch 1`. The live list updates during the batch. Comparison and encoding run after the copies close.

The host suppresses ordinary automatic spawns and suspends unrelated enemies until cleanup. The driver checks floors, territories and stock queues, then binds each guest visual to its host-issued enemy ID. Both sides must be ready before the timed window. The client mirrors the host's enemies. Arena tests require PvP off.

In `separate` and `join`, each player approaches using ordinary movement and attempts stock weapon input at 40%, 62% and 84% of the active time. Stock cooldowns, injuries, misses and damage rules still apply. Player HP is restored after measurement. There is no scripted finishing blow.

In both companion modes the players observe without swinging. The host checks that the enemy ignores both humans using stock smoke cover or verified distance, then leaves target selection to the AI. The test requires two active supporters and records whether the enemy acquired an ally. Unsafe placement, an unconfirmed loan, a human target or damage to an observer invalidates that trial. Unsupported targeting services stay unverified.

The script draws eligible classes without replacement. Reuse the printed `--seed` to repeat a draw. Separate fights prefer sites with at least 30 m of territory clearance and 40 m of spacing between opposing contacts. Cases marked `reduced_spacing` have at least 10 m and 20 m respectively. Actual cross-targeting invalidates isolation. If a recorded approach is missing, navigation and floor checks must succeed in the loaded map. A joined fight needs one compatible site.

Use `--all --plan-only` to preview the roster or `--list` to see selectable classes. `blocked.json` accounts for missing layouts and story or event requirements. Never force a boss outside its original sequence. Put a file called `STOP` in the printed results folder to stop between batches. Continue with `--resume "<results folder>"` using the same sources, driver, PAK, batch size and capture flags. Recorded cases are preserved.

For compatible modded enemies, pass `--catalog "<directory>" --mod-pak "<content.pak>" --enemy "<class key>"`. The directory contains `roster.csv`, `sites.csv` and `map-spawners.csv` in the same formats as this checkout. Use a stable, non-personal key and a generated class with a supported mesh under the game's enemy content path. The PAK is copied to both disposable games. The class must be the actual single eligible enemy in its ordinary spawner. A class name alone cannot supply placement, AI or assets. No input may specify a remote URL. Test only local content you trust.

### Watching and recording

Both flags are optional and can be combined. `--show` opens a read-only preview of both game views. The games keep running on the private desktop. Close the preview to stop watching. This leaves the test running. Preview requires Python with Tcl/Tk.

`--record` (also `--video`) writes a silent `fight.mp4` per encounter. The host is on the left and the guest on the right. Install `opencv-python-headless` in the runner's Python environment if OpenCV is missing. Recording uses only the two game viewports. It captures neither desktop content nor system audio.

The game renders each requested frame synchronously. Capture can affect frame times and combat timing. Use plain runs for performance comparisons. Both options target eight frames per second during the active fight. A blank panel marks a missed frame. The times below the views are capture requests on the shared clock. Check `video.json` for counts and gaps. At 800 × 450 per view, budget up to 350 MiB of scratch space per 15-second encounter in a batch. The runner removes the temporary video frames after a successful decode check or a preview-only run. A failed encode leaves the source frames available. Setup failures may produce no video.

### Reading results

Open `results/<timestamp>_arena/progress.txt` for one row per creature. It updates at case boundaries. A recorded case still needs analysis. Done means the measurements are complete. A negative result can still be a complete measurement.

Read `summary.md` for the results. The matching `index.json` and per-case `summary.json` separate boolean checks from measured counts, HP loss and timing in milliseconds. The evaluator distinguishes targeting, one attack, repeated attack cycles, actual damage and accepted player input. Companion tests check enemy-to-ally and ally-to-enemy interactions. A missing or ambiguous observation is `null`. A shared fight can legitimately favor one target.

The combined report and progress file identify the UTC start, multiplayer version, Git revision when available, SHA-256 fingerprints of the mod source and full test source, and SHA-256 of the test DLL loaded by both copies. The source hashes include uncommitted changes. The test DLL includes instrumentation, so its hash is specific to the test build.

### Comparing repeated runs

Repeat the same command and pass the printed result directories to the averaging script. Use the same `--seed` with `--qty` for the same sample.

```powershell
python -B tests/combat_test/arena_average.py "tests/combat_test/results/RUN_A" "tests/combat_test/results/RUN_B" -o "tests/combat_test/results/averages.txt"
```

Each creature and mode gets separate host and guest counts. A result of 3/4 means three positive observations in four measured runs. Each similarity score shows its own sample count. Missing readings, invalid pairs and interference do not count as negative answers. Each run counts once even if a directory is repeated. The script rejects incompatible measurements for a shared creature and mode, including different capture settings. Review the listed hashes before interpreting small differences.

The `similarity_10` scores compare the two sides field by field. Counts and durations use ten times the smaller value divided by the larger. First-event times within 150 ms score 10, then fall as 1,500 divided by the difference in milliseconds. Missing observations and two zero counts get no score. Warnings such as a pre-existing injury or a missing companion leave other measured scores available. For interrupted cases the scores describe only the recorded window. An invalid pairing or a lost host authority invalidates the comparison. Equal counts alone cannot establish success. Check the booleans first.

The default also compares playback on each machine. The probe reads animation progress, playing audio components and active particles directly from the engine. It pairs observations by actor and asset within one second. A network message alone earns no playback credit. Short effects can escape sampling, a sound bank may contain several cues, and component state alone cannot prove audibility or final pixels. Check `media` in the JSON for missing coverage and timing differences.

Add `--full` for world snapshots, projectile trajectories and additional effects. Re-evaluate saved data without launching via `python -B tests/combat_test/arena_report.py "<case directory>"`. Keep all raw data private.

## Commands

Run from the repository root. The [catalogue](CATALOG.md) describes the roster, exclusions, sites and evidence limits. Use a key from the first column of `--list`.

| Purpose | Command |
| --- | --- |
| Show all mob keys and prerequisites | `python -B tests/combat_test/run.py --list` |
| Mountain-spinner | `python -B tests/combat_test/run.py --mob 1280` |
| Tidal-freezer | `python -B tests/combat_test/run.py --mob 1310` |
| Different keys in one run | `python -B tests/combat_test/run.py --mob 1110 1280 1310` |
| One specific encounter | `python -B tests/combat_test/run.py --mob 1280 --scenario client --group solo` |
| Two focused cases | `python -B tests/combat_test/run.py --mob 1280 --scenario-group client/solo mixed/mixed` |
| Targeted viewport captures | `python -B tests/combat_test/run.py --mob 1280 --scenario client --group solo --visual` |
| Preview the full matrix without launching | `python -B tests/combat_test/run.py --all --plan-only` |
| Run the full roster | `python -B tests/combat_test/run.py --all` |
| Build the probe only | `python -B tests/combat_test/run.py --build-only` |
| Offline regression tests | `python -B -m unittest discover -s tests/combat_test` |

For a new revision use `python -B tests/combat_test/run.py --replay tests/combat_test/results/ROUND`. Replace ROUND with the printed timestamp. This freezes case keys, positions, partners, origins, timing and schedule seed in a new round directory. Pass `--visual` explicitly to collect images. Keep the tests separate from any release build.

Use `--until YYYY-MM-DDTHH:MM:SSZ` with a future UTC deadline, or place a file named `STOP` in the printed round directory to stop between launches. `--focus 1280 --limit 1` prioritizes one complete triplet and keeps other planned cases unrun. The default reserve is 20 GiB. Remove the STOP marker before using `--resume tests/combat_test/results/ROUND` with the unchanged sources, binary and fixtures. A partial role is preserved. Start a fresh replay to repeat an interrupted role.

## What the runner measures

- Each roster entry has five target arrangements (`host`, `client`, `host_companion`, `client_companion`, `mixed`) and two groups (`solo`, `mixed`). Each combination has a single-player control and both host-origin and client-requested multiplayer runs. In the single-player client control, the one real player occupies the client role. A single-player mixed control cannot reproduce a second human.
- Production spawn conditions remain in charge. The two processes agree on the plan hash and target map before loading. The host authorizes the request before travel. An ordinary unoccupied eligible queue can use the native spawn path. Many enemies are created as the level loads. The logs distinguish a native BeginPlay, an existing resident, a queue request and the independent client display. A successful handshake alone does not establish a new spawn. The harness does not create an unsupported boss outside its encounter or teleport its AI away from its native territory.
- The players stage approximately 320 cm apart on checked ground and face the same encounter. The default active window is 20 seconds. The director uses stock input for swings, withdrawal and return. Both processes use `-FixedSeed` for the engine’s zero seed. The independent schedule seed selects the search pattern. Frame timing, class-specific random streams and stock choices can still differ. Fresh processes are the default. Batches larger than one reuse character state and are exploratory.
- The debug HP action follows the installed `Script/DebugMenu/Pages/Action.as` and `LibDebug.SetPlayerHp`. The player is refilled to the character’s native maximum after damage sampling. The test records each intervention separately. A single lethal hit can still interrupt a run. One-damage cheats and invincibility remain off.
- After the active window a separate 8.3-second segment attempts a bounded landing on the subject, returns the player and applies a labelled terminal stock hit on the owner for eligible ordinary enemies. A teleport is not proof of support. The floor and movement base must identify the same actor. Scripted defeat is separate from naturally observed AI damage. Some protected encounters cannot enter this segment.
- Telemetry is the default. Interval and event snapshots include off-camera actors from the loaded world. Independent measurements of mesh, pose, clip, material slots, texture parameters, widget text, floor, target, HP, effects and audio are kept separate from received data. Missing fields stay unknown. An observed audio cue does not certify audibility. A material parameter does not prove a pixel appeared. Very short unreflected effects between samples may be missed. Visual reruns add private viewport PNGs. No video is recorded.

## Evidence and review

Each `results/ROUND` contains a frozen manifest, source and seed hashes, `_batches` with launcher safety reports, an `index.json` and a ranked list of findings. A case directory contains `case.json`, role reports, `summary.json` and a lossless `telemetry.zip`. The client-request case points back to its matched baseline with `baseline_key`. The archive retains `events.jsonl`, `effects.jsonl`, individual `snapshots/frame_*.json` and `mismatches.jsonl`. ZIP contents are checked before loose copies are removed. Optional screenshots stay alongside the archive. `--raw` keeps all files directly readable.

To inspect files, use `python -B tests/combat_test/archive.py unpack CASE_FOLDER`. Recompare with `python -B tests/combat_test/compare.py tests/combat_test/results/ROUND`. These commands do not launch the game. Relative paths in the reports identify the underlying evidence. Timings use milliseconds from the shared encounter start and the machine’s monotonic clock. Setup observations remain separate.

Report blocked, unrun, incomplete and measured cases separately. A class lacking a safe site, approach, partner or story precondition must never silently pass. Review the original stock baseline against the host first, then compare the independent guest and the two spawn origins. The comparator provides measurements and flags. Scoring is an independent review step.

Results, screenshots, logs and safety reports are private working artifacts: they can include local paths, process information and save fingerprints. Review and redact any selected evidence before sharing it; do not commit whole result folders or local configuration.
