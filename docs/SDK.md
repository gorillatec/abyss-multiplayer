# Keeping the multiplayer mod lightweight with the retail SDK

Use the game to decide what happens. Use multiplayer code to establish who can ask, which world and actor the request belongs to, and how each other player learns the result. The goal is less work per frame, fewer bytes per peer and fewer duplicate rules to maintain.

## Start with a reproducible baseline

| Reference | Files under `src` | Source lines | Distinct literal function paths | Release `main.dll` |
| --- | ---: | ---: | ---: | ---: |
| 0.1.144 | 99 | 45,945 | 360 | 2,831,360 bytes |
| 0.1.146 before the new combat trials | 104 | 47,808 | 369 | 2,931,200 bytes |
| Fourth experimental revision | 104 | 48,588 | 372 | 2,989,568 bytes |

These are x64 Release measurements on the same toolchain. Source lines include comments. Compare the same compiler, dependencies and flags, and report the mod DLL separately from the Steam runtime. A smaller DLL says nothing by itself about frame time or multiplayer correctness.

The 0.1.146 baseline had 701 literal function references and 361 direct `ProcessEvent` call sites. Repeated references to a getter and repeated invocations in a frame are different measurements. Count actual calls before adding caches.

### A measured size experiment

An isolated 0.1.146 build moved the reflection setup and native call to `GameplayStatics.GetAllActorsOfClass` out of the `for_each_stock_actor` visitor template. A single non-template helper took a caller-owned, aligned parameter frame and returned the array view. The visitor retained world and class checks and released the array on every exit. Only `game_bridge.cpp` differed.

The experiment added eight source lines and reduced the Release DLL by **20,992 bytes**, from 2,931,200 to 2,910,208 bytes. The executable `.text` section decreased by 20,656 bytes. This measures compiled size only. The experiment is separate from the combat revisions. Before adopting it, compare streaming, actor lists, cleanup and frame time for combat, fishing and loot. Native session tests alone cannot verify Unreal actor enumeration.

## Verify a proposed SDK replacement

1. Reproduce one positive and one negative case in an isolated copy. For a weak hit, record a body hit, a weak hit and a miss. For a menu, record who owns input while opening and closing.
2. Trace the stock caller in AngelScript or the cooked Blueprint. Identify its prerequisites, authority, collision profile, owner, call order and cleanup. Use SDK headers for signatures. The editor project cannot supply the game's compiled behavior to the mod.
3. Check the runtime object dump from the same game build. The [offline checker](../tests/stock-discovery/check_sdk.py) reads the dump locally and lists unresolved literal function paths with source locations.

```powershell
python -B tests/stock-discovery/check_sdk.py --dump "<private UE4SS object dump>"
python -B tests/stock-discovery/check_sdk.py --dump "<private UE4SS object dump>" --source tests/combat_test/native
```

4. Check the reflected owner and flags, parameter count, field types, struct identity, sizes, offsets, array bounds and return storage. Read bitfield booleans through their native field accessors. Keep UObject access on the game thread. The checker cannot validate any of this or find dynamically assembled names.
5. Instrument the call once. Capture what the game actually changed, including a rejected action or a delayed callback. A returned attack calculation, a packet receipt and an HP change are three separate observations. Avoid calling a random or stateful function a second time to inspect it.
6. Replace only the duplicate decision. Keep validation, authority, lifetime checks, save isolation and recovery. Remove the superseded implementation after the new path passes the same cases. Report any remaining fallback and its trigger.

**Worked example.** The retail dump exposes `AnimSingleNodeInstance.GetAnimationAsset` and `SkeletalMeshComponent.GetPosition`. The old observer also looked up an unavailable `AnimSingleNodeInstance.GetCurrentTime`. Checking availability before lookup dropped measured observer time in the first paired solo guest from 6.1 to 0.4 ms per tick in successive trials. Other workload varied, so this is a diagnostic observation. The revised probe reads the mesh position only for a verified single-node animation. Montage time still comes from the active montage. No shipping feature needs to know the test's timestamps.

## Where the game should own behavior

| Area | SDK and stock data | What the mod still owns |
| --- | --- | --- |
| Enemy discovery | `MIASpawnBase`, its territory check, live spawned list and actor lifetime | The host validates a placement and current visit. Distinguish an existing resident from an accepted request. Bind one visual per actor instance. |
| Target selection | Native AI controller, perception, threat state, behavior tree and blackboard | Admit an eligible player or ally as a valid target. Exclude parked and render-only actors. Preserve the game's own target changes. |
| Party | `MIAGameModeBase.GetParty`, `AddParty`, native supporter possession and existing story reservations | Separate the player's logical ally slot from a temporary native seat. Confirm the old brain has paused before activating another, and restore exactly what was borrowed. |
| Combat | Component queries, physics bodies, `MIABattleFunctionLibrary`, `EventSendDamage`, point damage and `MIAAbnormalState` | Verify the action, gear, reachable contact, cooldown and recipient. Transmit one observed result per valid contact. Preserve direction and resistances. Treat curse and scripted encounters separately. |
| Motion | Native animation assets, montages, socket transforms and movement components | Send changed state, instance and phase. Interpolate the visual against the consumed sample. Record restart and terminal edges separately. |
| Effects | Native particle, sound, projectile and attachment assets | Resolve a short, validated event against the local owner. A guest replays cosmetics without creating another damaging actor. Never repeat a possibly successful native dispatch. |
| HUD and menus | Stock labels, widgets, camera projection, visibility, input actions and fades | Supply the correct subject and health. Evaluate projection and local visibility on each viewer. Only the foreground menu owns input. |
| Loot and saves | Native item, resource, inventory, save and restore workflows | Validate claims once on the host. Keep separate server and player identities, preserve the selected checkpoint, and reject duplicate grants or writes during travel. |

## Organize the implementation by cost

- **At startup and world entry**, validate stable native signatures and subscribe to supported lifecycle events. Seed a census for already loaded actors. A streaming miss is temporary. Keep weak object identities and discard them when the world, generation or object serial changes.
- **On the game thread**, resolve the current pawn once. Read fields before a reflected call invalidates borrowed storage. Copy only plain values and immutable descriptors into the existing [bridge](../src/game_bridge.cpp). Never hold the mailbox lock across an SDK call or network send.
- **On the session pump**, keep peer checks, visit identity, ordering, bounds and serialization in [Session](../src/session.cpp). Reuse the existing roster, action and effect paths. Avoid introducing one packet type per creature.
- **During steady play**, process movement for changed actors and run full-class discovery as a bounded reconciliation step. Keep an explicit recovery path for missing lifecycle callbacks. Delay optimization until the cost of discovery, presentation and observation has been measured separately.
- **On teardown**, revoke borrowed seats, release just the AI pauses the mod acquired, flush pending receipts for the old visit and retire stale pointers. An unsuccessful removal needs a verified retry before that seat can be reused.

## Budget the wire format

[The session encoder](../src/session.cpp) already coalesces motion and preserves unsent changed rows. Player motion has a 5-byte header and a 34-byte row. A batch of 15 rows costs 515 bytes before transport overhead. An ordinary enemy motion row has a 4-byte actor ID and four floats for 20 bytes. Some variants also need aim or flight angles. Unchanged enemy rosters have a 200 ms heartbeat. These limits describe encoding and scheduling. Measure actual traffic under load separately.

Keep the baseline reliable, coalesce replaceable movement, and retain separate delivery for actions that must survive packet loss. Send a stable definition on join or change instead of repeating a full asset path per movement sample. Use serials to make non-repeatable events idempotent. Bound all lists and reject malformed values before committing state. A wire-format change requires a shared compatibility version, old-packet tests and new-packet round trips.

Measure payload bytes, message counts, outstanding reliable bytes and oldest pending age per peer and event family. Record idle, moving, fighting, joining, leaving and retrying. Include fan-out to multiple viewers. A frame counter cannot supply a byte count. A local pipe test verifies application behavior and leaves Steam delivery, real latency and packet loss for a separate transport test.

### Measured example

The four final paired Mountain-spinner trials measured 2,028–2,706 outgoing payload bytes/s on the host and 264–389 bytes/s on the guest. Each rate divides the change in the two payload counters by the time between the first and last active network samples (19.34–19.78 seconds). The counters include reliable and transient session messages. They exclude test commands, local pipe framing and Steam overhead. The runs used a single guest. A stationary party, a larger group and a cold join need separate measurements.

| Case | Host reliable | Host transient | Guest reliable | Guest transient |
| --- | ---: | ---: | ---: | ---: |
| Solo, host initiation | 769 | 1,428 | 200 | 71 |
| Solo, client request | 724 | 1,304 | 188 | 76 |
| Mixed, host initiation | 1,289 | 876 | 322 | 67 |
| Mixed, client request | 1,398 | 1,308 | 315 | 47 |

All figures are bytes per second, rounded independently. Request origin identifies the test plan. A pre-existing resident can still satisfy discovery, so a fresh spawn needs its own lifecycle proof.

### Review the next change

| Candidate | Existing code to inspect | Smallest useful change and measurement |
| --- | --- | --- |
| Discovery | [Actor queries](../src/game_bridge.cpp), [territories](../src/guest_spawn_authority.inc) | Factor out the checked native query so each visitor specializes only its loop. Preserve the caller-owned parameter frame and exactly one array release. Compare compiled sections and validate the same streamed actors before changing scan frequency. |
| Guest strikes | [Melee result](../src/enemy_melee_result.inc), [point damage](../src/enemy_damage.inc) | Match the original collision argument, item owner and attack phase at calculation time. The later `BP_OnHit` callback receives an existing result. Victim tags alone cannot reconstruct earlier native inputs. Test the hit and the resulting sound independently. |
| Ally ownership | [Companion seats](../src/companion_guard.inc), [party messages](../src/party_session.inc) | Require positive ongoing proof of visibility, collision, possession and a single active brain. Count retries, actor churn and bytes while stationary. Log changes of failure reason rather than repeating the same line on every tick. |
| Presentation | [Combat observer](../tests/combat_test/native/observe.inc), [network timing](../tests/combat_test/native/driver.inc) | Compare the exact captured state, received state, target consumed by the actor and observed mesh. Fix the earliest divergent stage. Keep the original end-to-end latency result even when the last stage agrees. |

## Decide whether to keep a change

| Check | Evidence |
| --- | --- |
| Native parity | Same fixtures, placement, timing and both request origins. Record stock, host and guest separately. Verify party seats and save hashes after exit. |
| Cost | Compare p50, p95 and peak game-thread time, actor scans, queue depth and packet bytes. Include observer cost. Repeat a cold join and a warm steady-state case. |
| Faults | Duplicate, late and reordered input, missing assets, replaced actors, death, interrupted travel, full party and failed restoration. Test unsupported families explicitly. |
| Presentation | Compare the last applied state with the live mesh and separately compare host output to guest presentation. Test visible and hidden camera positions. Use targeted captures and listening checks for claims that telemetry cannot prove. |
| Distribution | Run [standalone tests](../CONTRIBUTING.md#test), the [combat harness](../tests/combat_test/README.md) and public-file checks. Exclude SDK exports, logs, profiles, local configuration, private evidence and probe binaries from the distribution. |

For each patch, list SDK substitutions separately from protocol and scheduling changes. Include the measured cost before and after, retained fallbacks, tests performed and unresolved cases. Keep the previous behavior if the only gain is fewer lines and the replacement increases risk.
