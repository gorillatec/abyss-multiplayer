# SDK compatibility review

Scope covers the Steam build 10136809 gameplay code and Unreal Engine 4.25.4. The recovered SDK supplies offline evidence about the shipped game. Use the live game's reflected types and actors when applying changes.

## Findings

- The main module has 1,863 different offsets across 2,877 fields shared by the editor and the historical runtime dump. Importing editor offsets directly would break the retail layout.
- The current gameplay source has 280 direct calls to the reflection helper with a literal function name and numeric parameter count and capacity. These cover 230 distinct functions. All counts match the historical records. Dynamic paths and unobserved native execution require their own checks.
- The original review flagged five frame allocations. The shipping evidence for their final parameters fits all five. The table below gives the end of the final field, which may precede alignment padding. Keep the live parameter size and field checks.

| Native function | Last runtime field | Frame capacity |
| --- | --- | ---: |
| PlaySlotAnimationAsDynamicMontage | Object at 40, width 8 | 48 bytes |
| CreateDynamicMaterialInstance | Object at 24, width 8 | 32 bytes |
| SetFloatCurve | Name at 8, width 8 | 16 bytes |

The stock spawner's reflected array offsets are 0x220 for SpawnEnemies, 0x268 for EnemySizeInfos, 0x2A0 for SpawnedList and 0x2B0 for SpawnStack. The runtime snapshot agrees with these guards. The private readiness and BeginPlay bits lack reflected fields. Check the executable fingerprint, the live native class, its size and the actor's world before reading them. The cause-of-death getter has a separate signature check. Its return structure has DeathType at 0 and ID at 4. Never accept a new layout just because a byte happens to be in range.

## Player ownership

Of 572 direct Blueprint player lookups, 571 pass zero. The remaining FindPlayer task uses a PlayerIndex member. All 24 recorded AngelScript lookups use zero, including sample and debug code. These are call sites, not runtime frequencies.

| Path | Decision |
| --- | --- |
| Local UI, camera, controller and save selection | Retain the local player. The mod validates the PlayerIndex parameter before making the local controller call. |
| Supporter life-bar initialization and updates | Both stock controller lookups supply the local HUD. A global redirection would affect the wrong screen. |
| Supporter targeting | Resolve the original peer, visit, companion and seat. Check actual perception, visibility, collision and the AI controller. The stock combat-target task can read player zero's combo, but the active supporter tree also uses a native nearby-enemy service. Do not overwrite the shared PlayerActor blackboard key. |
| Enemy core | Several zero-index accesses control input, HUD and scripted QTE transitions. Keep them separate from ordinary party-based detection and damage attribution. |

## What changed

- A temporary supporter handoff can accept the verified idle facial expression while retaining the veto on active attack and unknown notify states. Failed holds log once per offer. A hidden living supporter can be recalled through the stock ShowAndTeleport call using the guest's validated combat pawn. Failed recovery releases the seat.
- The host verifies a real weapon contact before starting an absent stock opening combo on its transient guest pawn. It preserves an existing combo and balances its own start and end. Only the host runs the stock calculation. A native damage-causer actor carries the weapon and the actual attack result through point damage. This avoids reclassifying a guest pick as a bow. Later combo stages and audible output need separate verification.
- The [arena tests](../tests/combat_test/README.md#paired-combat-test) separate the local controller from the logical combat actor and record actual damage. An apparent hit, a selected target and a change in HP are separate observations.

See the [SDK implementation guide](SDK.md) for validation steps. A match in the [function path check](../tests/stock-discovery/check_sdk.py) establishes that a symbol was present in the supplied dump. It cannot prove runtime behavior, correct parameter interpretation or multiplayer parity.
