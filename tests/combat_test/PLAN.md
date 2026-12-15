# Combat fidelity repair plan

The next change should establish which actor made each decision and when the other player saw the result. Keep native AI, combat collision and battle calculations on the host. Preserve client movement collision, camera and local UI queries. The guest can submit an action or a spawn request. Only the host can confirm a target, contact, damage, status change or death.

## What the four rounds established

The independent review covered four multiplayer rows out of 4,120 per round. Map 23 supplied a Mountain-spinner (1280) versus a guest and a mixed encounter with the Ice variant (1282). Both scenarios ran with host and client initiation. Each had a single-player control. The final score was **3.375/10** across those rows, with 4.00 solo and 2.75 mixed. No other species earned a result. A client request was recorded, but neither origin has complete proof of equivalent spawn activation.

| Round | Score | Finding to carry forward |
| --- | ---: | --- |
| 1 | 3.375 | The host's guest proxy ran out of its 100 HP before the guest did. An ally targeted a hidden enemy. |
| 2 | 3.375 | Corrected proxy stats matched first damage at 76.5625. Rotation effects began reaching the guest. Follow-up contacts still needed separate checks. |
| 3 | 3.750 | Fewer hidden-target readings followed the stale-target change. Solo gauge binding and measured facing improved. |
| 4 | 3.375 | The ordinary shell hit dealt 1 instead of 30. The host reproduced the 264.5 weak hit. The guest-controlled weak hit remains unverified. First detection and attack timing lost points. |

Keep the verified health and armor changes. The last score alone cannot establish that contact resolution caused the timing regression. The following work is proposed. Each step needs its own before-and-after replay.

## 1. Make the comparison trustworthy

- **Clock and cost.** [The driver](native/driver.inc) reads the clock at tick entry. [The recorder](native/probe.cpp) pairs that value with an elapsed time read later. In the four mixed multiplayer traces the absolute gap at p95 was 93–94 ms, peaking at 109 ms. The mixed stock trace peaked at 16 ms. One guest segment ran at 6.2 ticks/s. Record one capture timestamp, tick start, capture end and actual event time separately. Measure callback-to-send, receipt, application and presentation independently. Keep the 150 ms tolerance. Never subtract a guessed delay.
- **Identity.** Correlate every stage with campaign, map, visit, generation, actor instance, action instance, contact and child ordinal where applicable. Map process-local object IDs to this record at spawn and retire the link at teardown. A received field proves delivery only. Observe the applied state independently.
- **Observer cost.** Repeat stock against stock, then compare event-only and full observation under the same schedule. Measure frame times, missed samples, peak queue depth, bytes per client and allocation cost. Keep complete snapshots in scored runs. Reuse verified live actor handles, invalidate on destruction and travel, and serialize copied values away from the game thread only if profiling supports it. Keep UObject calls on the game thread.
- **Spawn proof.** Across four rounds all 12 explicit [client spawn attempts](native/encounter.inc) recorded `submitted=false`. The guest had already linked each subject at 0–16 ms, before the attempts at 250–391 ms. Eight attempts were inside the placement territory, four outside. [Automatic requests](../../src/game_bridge.cpp) occurred under both origin labels in round 4 without a placement ID in the log. A rejected explicit attempt does not rule out an earlier automatic request.
- **Origin control.** Separate resident discovery from fresh activation. For the latter, verify a vacant eligible placement and correlate the automatic or directed request, sender, territory result, rate limit, host acceptance, stock spawner, first native actor and exactly one guest representation. Block the case if the placement cannot be reset safely. Preserve the normal mod transport. Do not spawn a second AI on the guest.
- **Comparable controls.** Match position, approach, facing, equipment, player level, health interventions and animation phase. Compare identical candidate sets first. Keep the larger mixed fight as a separate stress case. A single-player human with Jiruo cannot reproduce two humans with two allies. Record repeated outcomes before attributing random injuries or target changes to a code defect.

**Acceptance.** One time source per observation, proof for both request paths, no double spawn on replay, and an explicit unsupported result wherever the observer cannot determine the outcome. Preserve the existing score and thresholds for earlier runs.

## 2. Fix ownership before tuning aggression

| Code review finding | Change | Check |
| --- | --- | --- |
| [Session](../../src/session.cpp) can delegate a map to a guest while the host is dead or elsewhere. [Party relay](../../src/party_session.inc) also supports a delegated sender. The scored same-map cases end on authority transfer. | Separate permission to request from authority to simulate. Use the existing campaign, map, visit, generation and actor identity to reject stale or foreign state. Test who actually produces each accepted update. | Replay out of order, duplicate requests, old visits, same map across campaigns, death, retry, host arrival and disconnect. Zero accepted client-authored enemy decisions. |
| [Guest view](../../src/guest_enemy_view.inc) parks a stock enemy. [Ally cleanup](../../src/companion_capture.inc) clears a target only between attacks. Tiare selected the hidden 1280 in 71/150 and 106/168 active observations. | Prevent parked actors from entering target selection. Bind one native host supporter to each eligible guest ally. Keep logical player ownership separate from native party slot, visual actor and damage instigator. Suppress only the corresponding guest combat brain after binding succeeds. | No hidden targets, exactly one decision maker per ally, correct threat and damage attribution. Test identical allies, full slots, owner death, retry, travel and restoration of the original party. |
| Stock 1280 chose Jiruo first at 6,078 ms. Both mixed hosts chose the human first at 3,297 and 3,422 ms. | Audit target leases, proxy visibility and sensing against matched controls. Compare first detection, switches, loss of sight, withdrawal and return. Inspect special overrides such as [Splitjaw alert](../../src/enemy_player_target.inc) before retaining any speed or aggro exception. | No forced target rotation. Require evidence of native detection and attacks on each eligible target, including the connected player's ally. |

**Architecture decision.** A host which has unloaded a map cannot run its native enemies in that world. First prove same-map continuity during host death. Separately test whether a host-controlled world can remain active during travel. Removing the handoff by itself risks freezing every remaining player. Keep cross-map fidelity marked unresolved until both continuity and host authority are demonstrated.

## 3. Share the result of each contact

[Current melee resolution](../../src/enemy_melee_result.inc) tests a root-to-sample line swept with a sphere against one named weak component. Several failure paths return ordinary mesh or fallback damage. In stock a tagged weak hit dealt 264.5 and a shell hit dealt 1. In the solo guest-target case both origins produced three 1-HP guest strikes. In the mixed client-request case the host's own weak contact at 6,688 ms applied 264.5 by 6,766 ms. The strike phases differed. This warrants a controlled contact test before changing multipliers.

1. Validate sender, visit, action, held item, hit window and range on the host. Reconstruct the stock sweep between verified attachment poses. Resolve the first eligible body or tagged weak component using the native collision filters. Keep missing data, a miss and a real armor contact distinct. Reject impossible or stale strikes.
2. Resolve the stock result once per confirmed contact and preserve its hit component, impact direction and damage type through [damage application](../../src/enemy_damage.inc). Measure actual HP and condition changes. Avoid a second random roll on the client.
3. [EnemyDamage](../../src/types.hpp) carries a serial, enemy, amount and stock species. Add only the missing confirmed outcome fields needed to reproduce directional reaction, status and displacement. Reuse receipt deduplication and visit checks, version new payloads and bound retry queues. One action can legitimately hit multiple times. The current session limits submissions by latest attack. Derive additional contact ordinals from verified native hit windows and cadence on the host. Never accept arbitrary new hit IDs from a peer.
4. Check matching weak, shell, miss, blocked, immunity, knockback, ailment, multi-hit, death and late delivery. A hit at 19,844 ms arrived at 20,047 ms. Count it once as late. Drain outstanding receipts after the active window without counting subsequent attacks. The observed right-sided reaction became forward on the guest. A single absent leg injury does not establish its probability.

## 4. Make the observer faithful

- **Pose and action.** [EnemyMirror](../../src/game_bridge.cpp) observations showed small p95 positional error (0.77–2.57 cm) while normal-spinner yaw error reached 167.33°. Actor tick reads the pending view. The [post-engine test callback](native/probe.cpp) publishes a new view before [reading session yaw and mesh rotation](native/observe.inc). These values may belong to different updates.
- **Independent timing check.** In round 4, 86 of 1,008 consecutive guest observations differed from the latest received facing by over 20°. Of those, 75 were within 6° of the preceding received angle and 69 within 0.01°. Count only paired motion samples of the same actor and network ID, with `hidden=false` and both times strictly between 100 and 20,000 ms. This flag does not prove visibility. Those 86 sample intervals ranged from 62 to 250 ms. They cannot establish a one-packet delay.
- **Decision.** Keep the original host-to-display comparison. Add a separate check of the exact consumed sequence against orientation and montage immediately after application. If that check passes, inspect publication scheduling and queue age. Otherwise inspect mesh axes, interpolation, root motion and shortest-arc turns across ±180°. Keep the 50 cm, 20° and 150 ms limits. Do not globally raise the packet rate.
- **Child effects and sound.** One rotation emission at 16,188 ms had no observed counterpart. Three others were 422, 688 and 281 ms late. The bridge discards a spinner cue after calling [show_ring](../../src/encounter_effects.inc), which returns no success state. Track accepted, waiting for asset, spawned, expired and rejected separately. Retry only a confirmed pending cue within its original deadline. Key each child by source, action and child ordinal. Observe actual particle, projectile, contact, expiration and audio events. Check the unexpected bow cue on pick contact. Cosmetic playback must never create a second damage source.
- **Gauge and visuals.** The Ice gauge was absent in 50/50 and 57/57 guest samples. [Label binding](../../src/enemy_labels.inc) must follow local viewer eligibility. Match camera, distance, occlusion and recent hits. Compare mesh, materials, animation slots and effect assets. Use targeted visual reruns and sound checks for perceptual claims.
- **Death and collision.** The two solo death clips arrived 250 and 453 ms late. Keep [observer links](native/observe.inc) until positive end-of-life evidence. Check falling, impact, corpse, loot and removal separately. An unclassified object is insufficient evidence of despawn. Test support from above and below with grounded samples, including the intentionally walkable Footing-slicer.

## SDK reuse to verify

| Native mechanism | Intended use |
| --- | --- |
| `MIASpawnBase`, territory queries, `SpawnedList` and actor lifecycle callbacks | Preserve placement rules and link the actual live instance across the encounter. |
| `MIAGameModeBase.GetParty`, `AddParty` and `MIAAISupporterBase.ShowAndTeleport` | Test a reversible host supporter binding. Preserve occupied story slots and never put a render-only actor in the party. Check [existing guard logic](../../src/companion_guard.inc) first. |
| Primitive component traces, stock collision tags, `MIABattleFunctionLibrary.CalcAttackResultFromMeleeWeapon` and `GetDamageTypeClassFromAttackResult` | Use real contact geometry, damage type and resulting reaction for every compatible family. |
| `MIAAbnormalState` and [existing condition readers](../../src/player_checkpoint_live.inc) | Observe applied status deltas. Keep ascent and curse mechanics separate from ordinary injury. |
| Stock animation, widget, particle and audio instances | Reuse native presentation. Verify asset identity, attachment, phase and playback before adding more network fields. |

Treat reflected declarations as candidates. Verify function ownership, parameter layout, actor lifetime and behavior on the supported retail build. Keep all probes under this test directory. No per-species replacement AI, per-frame bone streams or replicated local UI.

## Rerun order

1. Lock the original Map 23 cases, 20-second window, both origins and independent control. Keep the platform and lethal probes separate. Add controlled weak and shell contacts plus guest companion isolation.
2. At each change, pair the spinner control with a different available family. Cover Rock-walker, Corpse-Weeper, Tidal-freezer, Valley Croaker, Octoliar and Footing-slicer. Compare solo and mixed across all five target configurations and both origins. First verify compatible placements. The [catalogue](roster.csv) lacks mixed partners for 1190, 1191, 1192, 1300 and 1340. Mark those rows blocked until verified.
3. Expand verified placements and compatible groups to the roster. Currently 960 rows have setup data and 3,160 await it. Report passes, failures, blocked cases and untested cases separately, alongside CPU and traffic changes. Retain the independent rubric and raw evidence locally. Never promote the four observed rows into a roster-wide score.

**Release recommendation.** Keep the build experimental while any confirmed guest-authored combat result, stale visit, duplicate actor or effect, missing or double damage, lost companion ownership or unverified teardown remains in the release scope. A high aggregate score cannot establish those guarantees.
