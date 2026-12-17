# Code review: Abyss Multiplayer against the upgraded Made in Abyss SDK

Review date: 2026-12-17
Mod: `D:\AbyssCoopBuild\AbyssMultiplayer` (HEAD `4d0b652`, version 0.1.146)
SDK evidence: `D:\Codex\2026-09-07\crashdump-written-to\outputs\MadeInAbyssModdingKit\Documentation`
Game build: Steam 10136809, UE 4.25.4 editor SDK

## 1. What changed and what it means for the mod

The SDK release is an evidence library, not a rebuild of the game. Its own limits are explicit:

- Editor readability, graph structure and recorded settings were checked; gameplay, networking, a retail cook and binary equivalence were **not**.
- Compiled game data omits source comments, layout and some defaults.
- In the main module, **1,863 of 2,877** compared field offsets differ between the historical UE4SS dump and the editor build.
- `protected_files` records **249** original local differences (37 edited maps, the project descriptor, config, 209 extra files). None of them is an update target.

For this mod the practical consequences are:

1. Nothing in the mod is a "Blueprint edit". It is a UE4SS C++ mod that reaches the game through reflection. So the SDK's Blueprint recovery does not by itself change behaviour; what matters is whether every **reflected name, signature, parameter layout and offset the mod compiles in** still matches the shipped game.
2. The mod is pinned to **UE4SS 4.0.0** and requires the player to merge `extras/MemberVariableLayout.ini` (three `[UClass]` entries) beside `UE4SS.dll`. That INI is the mod's only documented offset contract, and it is a manual, easily skipped install step.
3. The mod also **computes and writes native memory** in at least two places (a trampoline around the guest spawn executor and a direct write of the death-cause struct into the pawn). Those are the parts most exposed to a layout change, and neither is covered by the standalone tests.

## 2. Method

I built the evaluation around one question: *does every literal name the mod reflects still exist in the shipped build, with the parameter frame the mod assumes?*

1. Read `Documentation/RecoveryReport/README.md`, `summary.csv` and the metadata in all four SQLite files (build, engine, snapshot provenance).
2. Extracted the mod's reflection contract from `src/`: 597 distinct `/Game` and `/Script` path literals, 430 function paths, 82 `MadeInAbyss`/`LoadingScreen` native functions, 1,318 identifier literals, plus all `function(...)` parameter-frame expectations.
3. Resolved each against `RecoveredBindings/Bindings.sqlite` (`runtime_symbols`, `editor_methods`, `editor_parameters`, `editor_fields`, `runtime_enumerators`, `binding_links`) and cross-checked against the SDK headers under `Source/MadeInAbyss/Public` (1,012 headers).
4. Read the uncommitted working tree (25 files, +1,251/-224) as the current change under review.
5. Ran the offline checks that need no game install: `tests/check_public.py` and the 29 combat-harness Python tests.

Not run (environment limits): there is no MSVC/CMake on this machine, so I could not rebuild the DLL or run the C++ standalone tests (`tests/session`, `position_store`, `pose_buffer`, `replica_budget`, `enemy_retry`). Those remain an open gate before merge.

## 3. Results

### 3.1 Reflection contract: every native function resolves

All 82 `MadeInAbyss` and `LoadingScreen` functions the mod calls resolve in the runtime symbol table, and all 226 `function(...)` call sites agree with the SDK on parameter count. No name in the call table is missing from the shipped build. That is the single most important compatibility result and it is clean.

### 3.2 Parameter-frame capacity: resolved — no change needed

An initial pass against the editor table (`editor_methods.parameter_bytes`, `editor_parameters.size`) flagged five sites where the SDK number exceeded the frame the mod allocates:

| Site | Mod frame | Editor `parameter_bytes` | Runtime last param offset + size |
| --- | ---: | ---: | ---: |
| `AnimInstance:PlaySlotAnimationAsDynamicMontage` (`game_bridge.cpp:1385`, `shared_loot_animation.inc:255`) | 48 | 56 | 40 + 8 = 48 |
| `PrimitiveComponent:CreateDynamicMaterialInstance` (`enemy_death_material.inc:42`, `shared_loot_guest.inc:422`) | 32 | 40 | 24 + 8 = 32 |
| `TimelineComponent:SetFloatCurve` (`encounter_effects.inc:34`) | 16 | 20 | 8 + 8 = 16 |

Checking the **shipping** runtime layout (`runtime_symbols`) explains the gap: the editor records `FName` as 12 bytes, the runtime dump places the next field 8 bytes after it. For `PlaySlotAnimationAsDynamicMontage` the editor has `SlotNodeName` at 8 (size 12) → `BlendInTime` at 20, while runtime has `BlendInTime` at 16. Every parameter offset the mod resolves is therefore already inside its frame: last runtime parameter ends at exactly 48, 32 and 16 respectively.

This is the editor-versus-runtime difference the recovery report warns about (1,863 of 2,877 compared field offsets differ in the main module). The mod sizes its frames from the shipping layout, which is correct.

**Verdict:** no code change. Verified against `runtime_symbols` for all three functions.

### 3.3 Offsets: the mod already treats this as an assumption, but only partly

- `enemy_player_death.inc` derives the `MIACauseOfDeath` backing-field displacement from a byte signature of the shipping getter and only accepts the exact expected bytes. That is the right pattern.
- Everywhere else the mod relies on reflected `FProperty::GetOffset_Internal()` at runtime, i.e. the game's own layout, and validated it against `editor_parameters` offsets in this review. Offsets that matched expected structure: `MIACauseOfDeath` (`DeathType` at 0, `ID` at 4) matches `runtime_symbols`.
- `guest_spawn_executor.inc` hard-codes `ReadyOffset = 0x309` and `ActorPlayOffset = 0x5C` and patches the spawn entry with a trampoline. The game-build guard is there, but if the build changes and the expectation silently shifts, this is a crash. The admission code already checks the readiness byte; it cannot check that the offset is still the right one.
- `extras/MemberVariableLayout.ini` is the third offset contract and is a manual step in the README. If the enhanced layout changed, the mod crashes at startup and the only user-facing clue is `UE4SS.log`.

**Action:** tie all three to one recorded game-build/`steam_api64` version check emitted at startup, so a mismatch fails loudly with one line instead of a crash.

### 3.4 The working tree under review

The uncommitted diff is the `blackjack-bridge`, `companion-combat-sprint` and `sdk-stock-coverage` work: companion seat lending, guest melee result, encounter effects, enemy damage, party session messages, plus the native combat probe harness. Quick assessment:

- The code is defensive in the right ways: reflection results are type-checked before use (`GetClass().GetFName()`, `GetArrayDim()`, `GetElementSize()`, struct identity), `usable()` guards UObject lifetime, and pointer-identity re-checks are done after `ProcessEvent` calls that can destroy objects (`companion_guard.inc:134-153`).
- `stock_party_slots` (`enemy_guest_target.inc:31`) validates its own assumptions against the SDK: `Party` is a `TArray<AMIACharacterBase*>` at the expected `UObject*` stride, owned by the stock game mode class, and bounds `Num()` between `StockPartySlots` and `MaxSharedPartySlots`. That is exactly the check the recovery report asks for.
- `companion_guard.inc:128` reuses `MIAGameModeBase:AddParty` with an empty actor to clear a seat. The SDK commit message records `AddParty(int32, AMIACharacterBase*)` and `DeletePartyFromID`. The comment explains why the delete path is avoided (it can remove an unrelated local supporter). This is a semantic assumption about the native body, not a signature check — native behaviour is outside what the recovery evidence can establish. It is covered only by live testing.

Cross-check that *did* pass: all 29 combat-harness Python tests and `check_public.py` (183 file versions, 0 findings).

### 3.5 Residual risk the SDK explicitly cannot close

1. **Network flags.** The report: "A Blueprint can lack network flags and still inherit native behavior. The stored 572 Blueprint player lookups and 24 script lookups include debug and sample code. Reachability requires runtime observation." The mod replicates across Streaming bridges over Steam, so its "host decides, guest presents" split has to be proven by observation, not by reading this release.
2. **Placeholder actors.** 15 levels still carry 35 generic actors used as reference placeholders, and 21 operations in 4 maps depend on original classes. Any mod reference to those maps (map ids 03, 04, 07, 08, 10, 19, 26, 30, 41, 42, 43 per the list) needs a live check.
3. **Blueprint function names used via `GetFunctionByNameInChain`** (`SetListFocus`, `OnGimmickHit`, `EnemyDeathEvent`, `CheckInStart`, `DetachFromTree`, `FadeOutEffect`, `SetPanelFocus`, …) are not native functions and therefore are not in the bindings symbol table. They must be verified against recovered Blueprint logic, and the README already says a name match is "a candidate. Confirm the receiving instance."
4. **`MIAAIHumanBareHandsSet`** is a data-asset class; the mod's `load_typed_asset(... L"MIAAIHumanBareHandsSet")` path is fine on the runtime class, and its field `IdleWalkRun` exists (`ObjectProperty`, offset 48). No issue found.

## 4. Verdict and gates

| Gate | Result |
| --- | --- |
| Native names resolve | ✅ 82/82 + 226/226 call sites |
| Parameter counts | ✅ all agree |
| Frame capacity | ✅ verified against runtime layout (section 3.2) |
| Enum values (`EDeathType`) | ✅ match (UNKNOWN=0, ENEMY_DAMAGE=1) |
| Struct layout used by the mod (`MIACauseOfDeath`) | ✅ matches |
| Public-file scrub | ✅ 0 findings |
| Combat-harness offline tests | ✅ 29/29 |
| C++ standalone tests | ⛔ not run (no MSVC/cmake on this host) |
| Retail behaviour / networking | ⛔ out of scope of the SDK; requires live dual-client runs |

## 5. Plan I would follow before calling the upgrade "done"

1. **No code change from the frame review.** The earlier 5-site flag was a false positive; frames match the shipping layout. Re-run the resolver script whenever a reflected signature is added, comparing against `runtime_symbols`, not the editor table.
2. **Single startup build check.** Emit one log line naming the expected game build, `steam_api64` hash and layout version; assert `ReadyOffset`/`ActorPlayOffset` and the death-cause signature. Fail closed.
3. **Run the C++ tests** in `tests/session` on a machine with MSVC; the toolchain here could not. This is the only gap that blocks a merge claim.
4. **Live pair check** on the maps touched by the working tree (companion lending, guest melee, encounter effects, party messages) for: host/guest seat state after exit, save hashes, and the 15 placeholder maps.
5. **Confirm the Blueprint-name assumptions** from item 4 of section 3.5 against `RecoveredLogic` (`sdk_query.py function <Name>`), since a name hit is only a candidate.

None of this contradicts the SDK release; the mod's reflection contract survives it intact, and the only concrete code change the review demands is the frame sizing. The larger risk remains what the SDK says it cannot prove: runtime behaviour and networking.
