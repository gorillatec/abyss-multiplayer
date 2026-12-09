# Same-map multiplayer verification

Use matching builds, separate online Steam accounts, and copied test profiles. For the first end-to-end test, play in the same area of the same game mode and use one host and one guest.

| Check | Pass condition |
| --- | --- |
| Invite | The guest accepts the host's Steam invite while the game is open. Both clients connect under App ID `1324340`. |
| Same map | Both logs show the same local map key. Both players see a replica of the other player. |
| Movement | Move and turn from both sides. The other game updates the replica's position and facing. |
| Player collision | Join with the same copied save and separate if both spawn in the same spot. Try to walk through the other player from each window. Both should block movement once separated. Leave or change maps and check the capsule disappears with the remote character. |
| Stationary | Both players stop. The replicas settle at the latest positions. |
| Different maps | Travel on one client only. Both clients remove the other player's replica. |
| Rejoin map | Enter the same map again. Both clients show the peer at their current position. |
| Leave | Press F8 on the guest. The host removes the guest replica. |
| Restore location | Move the guest to a clear spot, leave the session, then reconnect from a different map in the same campaign. The guest loads the saved map and returns to the saved spot. Repeat after restarting the host. |
| Remote outfit | Wear different stock outfits and backpacks on the two players. Each window shows the other player's own outfit. Replace one backpack and verify the existing replica updates. |
| Held item | Equip, swap, and put away stock tools in each window. The other player sees the replacement mesh on the correct hand socket. |
| My Room mirror | Meet in **Deep in Abyss → Orphanage → My Room**. Watch the other player change a backpack or held item and move in front of the mirror. Check both reflections match their visible characters and disappear when a player leaves the room. |
| Stock action | Swing a held tool or use an item, and repeat the same action. The remote pose restarts for each action and resumes locomotion afterward. |
| Cosmetic effects | Eat an item, swing a machete, and run on ground that produces stock footstep dust while the other player watches. Verify that the matching particles and trail appear and clear cleanly. |
| Shared pickup | Pick up a loose item, gather an Ouba Leaf, and pick a Hegui Fruit as the guest. Compare with the host doing the same actions on fresh sources. The guest plays the matching stock motion with the current backpack, the source stays visible until the hand reaches it, and only the claimant receives it. Check the other client sees the motion and removal. |
| Pickup reach | Compare host and guest on equivalent loose items. Approach while facing the item, then turn away or stand on a ledge above it. The guest should have to enter the same stock pickup area. Try F7 outside it. Repeat with the stock Dismantle interaction. |
| Explorer backpacks and Light Balls | On a map with a placed explorer backpack, have two guests try to claim the same bag. Confirm one guest receives the backpack's item stacks and the source disappears for everyone. Repeat with an unlit Light Ball on the host's map. |
| Broken Mail Balloon | Use an ordinary grounded balloon on Map01. Check that the model is in the same place on both screens. Gather it as a guest and confirm that the balloon disappears on both screens and the guest receives the stock item. |
| Harvested plants | In Netherworld Gate, gather several Eternal Fortunes and Sainona Greens placements as a guest, then repeat with the host collecting. Watch the glowing mesh fade out while the darker mesh fades in on both screens. Stream out and return, then rejoin and check already-spent plants appear without replaying the fade. Press F8 during a fresh fade and check that the guest's own stock plant and prompt return. |
| Different plant selections | Use two copied saves that select different plants in Netherworld Gate. Watch a host-only Eternal Fortunes placement from both clients before harvesting. The guest should see the stock old mesh fade out and gray mesh fade in at the host's timing even though its save has no matching actor. Rejoin and verify the gray plant stays visible without replaying the fade or showing a pickup prompt. |
| Busy pickup areas | Place two guests in different areas of the same map where there are many pickups. Check that both guests can find and collect their nearest items. Then move one guest to the other area and check their loot view updates. |
| Host death and retry | Leave at least one shared item visible beside the guest, then die as the host and retry from the same map. The guest's loot should stay visible during the death sequence and become usable again as the host returns. Travel to a different map afterward and verify the old authority clears. |
| Interrupted pickup | Have the guest start a pickup and get hit before their hand reaches the item. If the hit interrupts the animation, the item stays claimable. If two players try the same pickup, only the one whose pickup reaches the host first receives it. |
| Stock pickup removal | Claim a loose item, an attached and dropped Hegui Fruit, an Ouba Leaf, a fish, and an enemy carcass from the guest. The host's inventory gets no extra item. Loose items hide, plants show their stock collected appearance, fish use their own fade, and carcasses use the stock death fade. Repeat the fish and carcass cases with the host collecting. |
| Hegui Fruit sparkle | Compare the gold sparkle on several attached fruits from the same distance on the host and guest. Pick one and check that its sparkle goes away with it. A detached fruit should have no tree sparkle. Move out of range and return, then leave the lobby and check that no standalone sparkle remains. |
| Plant glitter | Compare available Eternal Fortunes, Ouba Leaf, and Sainona Greens on both screens. Check the marker size and placement per plant, including a host-only plant. Harvest one and check that its glitter stops emitting while the mesh fades to gray. Rejoin and verify the harvested plant stays gray. |
| Shared wall ores | In Netherworld Gate, load copied saves with different legacy ore deposits. Compare the host's ore placements and sparkles on both screens, including a host deposit missing on the guest. With a stock pickaxe equipped, approach one as a guest and use the excavation prompt or F7. The host rolls the reward once and the deposit disappears from the shared view. Have two guests contend for one deposit, then try a host excavation and a guest reconnect. Check that only the winner receives the reward, spent ore stays gone, and leaving restores the guest's local ore placements. |
| Glass barriers | Break one of Map 26's three ordinary barriers on the host. On the guest, check both its mesh and collision disappear. Rejoin and verify the barrier stays gone. |

After the two-player test, repeat the movement, travel, and leave cases with multiple guests. Keep the host session active as one guest travels or disconnects. For later performance checks record player count, host frame time, and send queue growth.

## Guest-owned enemy map

1. Host from Orth in Deep in Abyss. Have a guest enter Netherworld Gate and approach a Man-toyer encounter while the host stays in Orth. The guest should see the usual stock AI and be able to fight it. The guest log should say it owns enemy simulation and record the encounter ID. Orth should have no copy of the enemy.
2. With the guest still there, take the host to Netherworld Gate. Check that both games show the same creature and that its movement and current health match. Compare the encounter ID from the guest's publish log with the host's display log. The host should see a single visual per roster entry.
3. Leave the host in Netherworld Gate and have the guest travel back to Orth. Verify that the old guest-owned visuals retire. The new owner starts with the local stock encounter state.

### Enemy persistence on retry

1. With copied Deep in Abyss saves, keep a viewer beside an ordinary encounter. Wound one animal and kill another. Record the survivor's shared ID, remaining HP, and position. Let the lobby host die and watch the survivor from the viewer's screen throughout the death sequence and loading screen.
2. Retry into the same map. Confirm there is one copy of the wounded animal with its previous ID and HP, it resumes moving, and a subsequent hit still applies to that ID. Check for a second award or a living copy of the killed animal. If the owner died while a Corpse-Weeper held a captive, verify normal movement returns to the captive during the wait.
3. Repeat with a guest simulating the encounter while the lobby host is elsewhere. Have another player enter during the retry and compare the survivor on both viewers. Finally, leave the map or disconnect the simulator during the death sequence. Verify a new owner can publish its own encounter and that survivors from the previous visit do not appear on an unrelated map.

## Group combat and lobby capacity

### Corpse-Weeper carry

1. With copied Deep in Abyss saves, meet in the **Forest of Temptation (Map 10)** at an ordinary Corpse-Weeper. Let it miss a swoop, then let its talons hit one player. Check that only that player leaves the ground and that both screens show the same bird climbing with the captive. Have another player enter the map during the carry and check their view.
2. Compare the captive's Curse warning and symptoms against an ordinary ascent from the same starting height with the same whistle rank and initial gauge. Check that a player standing nearby stays unaffected. Record the vertical distance gained and any stamina, health, or fullness changes.
3. Fire past the carrying bird, then hit it with a gun. The miss should leave the carry active. The hit should detach the captive immediately and start a stock fall from their current height. Compare a low release and a higher release with ordinary falls from similar heights onto the same terrain. Verify that landing applies damage once and movement returns afterward.
4. Repeat with a guest owning Map 10, then with a remote guest as captive. Disconnect the owner during a carry and check that the captive regains control and old carry state does not reappear on rejoin.
5. Check the owner and viewer logs for the same Corpse-Weeper roster ID. Position a companion in the swoop path and its player beside the path. Watch the windup, strike, lift and suspended pose on both screens. Shoot the bird and check that the companion falls and resumes following while its player retains control. Repeat with the other player's companion and with a remote player. Dismissing or replacing a captive companion must end that grip.
6. With **Carry fallen allies off**, kill a test character and check the bird leaves its body alone. Turn the option on as the lobby host and repeat with a player and a companion. Watch the dead body's limbs swing while the bird turns. Shoot it and confirm the body falls and settles against the terrain. Retry as the original player while a body is held and verify the newly possessed pawn moves independently. Turn the option off and check the cosmetic bodies clear on both clients.
7. In the Forest of Temptation, stand beside a solid tree so the bird can see the player but its body cannot fit on a direct approach. Also move behind a trunk after the bird starts a clear run. Watch the same bird ID on both screens. It should abandon or clear the blocked approach and resume flight, with its body upright at the obstruction. No grab should be reported through the trunk.
8. Step into open ground and repeat with the host and guest taking turns as the target. The talons should reach the target without the bird pushing against their capsule. Move aside before the talons arrive on another pass and confirm a miss. After a rescue or miss, check normal collision on the bird's next low pass and walk against the trunk to verify it still blocks the player. Compare the captive's landing with the stock fall in step 3.
9. Watch a swoop side-on on both screens. The bird should face forward during lineup, dive toward the target, then briefly extend its legs. Repeat with a guest and an owned companion. Look for the captive's feet actually leaving the ground. Compare the grip number on the guest with the duration and height in the host's release message.
10. Use open ground on Map 10 to let a distant Corpse-Weeper spot a player outside its spawn area. Compare the distance in the owner's pursuit message with the bird's approach on the guest. Break the sight line behind a cliff, then step back into view. When two birds are present, check that both can pursue and only one can carry a captive at a time.
11. Watch a bird hovering above Reg in a clearing. Leave Reg exposed and move the controlled player a few steps away. Check that the bird can switch to its talon attack and lift Reg. Repeat in the other player's party and after ownership changes. If a trunk blocks the swoop, verify the bird never grabs through it.

### Enemy ownership after death

On the copied Map 10 saves, damage a shared enemy and leave both players near it. Let the map owner die. Check that the surviving player's game resumes native simulation with the same animal ID, position, and remaining health. Respawn the first player and check that both games see the same animal continuing from the survivor's simulation. Repeat with a guest as the initial map owner and with the owner alone on the map.

### Other combat checks

- For Kudara (Shadow), compare the host and guest using the same weapon, combo, and hit location. Read the enemy's HP on the host before and after each strike. Record body hits and weak-point hits separately.
- With a host and four guests on copied saves, use a map where the host has no stock companion. Spread out around several ordinary enemies, then have all guests land hits at the same time. Confirm the host sees the damage on each enemy and that each guest loses HP only when their own proxy is hit.
- Have a guest leave the map during combat. Check that the other three guests can still fight and receive damage. When the departing guest returns, check that a fresh hit reaches that guest and damage from the previous visit does not.
- Repeat with a stock companion in the host party. Verify that the companion remains in the party and that all four guests still fight and take damage independently.
- With 16 Steam accounts, invite 15 guests. Move the whole group on the same map and check visibility on a guest that joined near the end. Spread out across several supported encounters and check that late arrivals can land hits and receive damage while earlier guests stay in combat. Check the host frame rate during that test.

## Stock companions

- Bring a stock companion on each copied save, then join on the same playable map and story mode. Check that both companions appear on each screen, show their stock appearance, and follow the player who brought them. Repeat with the same stock companion on both saves.
- Watch Jiruo draw, swing, and put away his stock pickaxe. Check the remote grip, trail, and reflected weapon when the companion is present in a scoped mirror. Check Reg’s helmet and wrists while idle, walking, and attacking. Walk into the other player’s standing companion and confirm it blocks movement, then leave or dismiss it and confirm the blocker clears.
- Have one player leave the map, come back, and disconnect. Only that player's companion should disappear with them and return on rejoin. Dismiss a companion while staying in the session and verify its remote copy disappears.
- Verify that the other player's companion does not take a local party slot or a health bar, draw attacks on your machine, or interfere with stock interaction prompts. Confirm the companion in your own party still behaves normally.
- Let a real stock companion attack a shared enemy and take damage while the other player watches. Verify the stock swing, hit reaction, and effects appear after contact, repeat on the same action, and clear when the companion leaves the map. Repeat with Reg and a weapon-using supporter.
- Have the controlled player hold Shift and rapidly alternate A and D on level ground, then on a slope. Compare the walk-to-sprint transitions and feet on both screens. Repeat after jumping, climbing, and crouching to check that those poses keep their normal height.

## Two games on one PC

Build the separate `tests/frame-pacing` CMake project with the SDK paths from the main build. In the test kit, put its `main.dll` in `Mods/AbyssTestFramePacing/dlls` and put an empty `enabled.txt` in `Mods/AbyssTestFramePacing`. Add `-AbyssTestFramePacing` to each copied-profile launch, alongside `-SaveToUserDir`.

Load a playable map on each client. This helper applies a 60 FPS cap through the game's settings. `Mods/AbyssTestFramePacing/frame-pacing.log` reports the gameplay tick rate, p95 and longest tick gaps, and the number of gaps of at least 50 ms while the window is focused or unfocused. To check rendered FPS, switch focus while both windows are visible and watch the FPS counter.

## Stock coverage

- On the baseline and candidate builds, use the same copied profiles, PCControls settings, map location, and 60 FPS test cap. Run the [discovery probe](stock-discovery/README.md) with **Ctrl+F11** while entering Netherworld Gate and again after nearby objects stream in. Repeat by the explorer backpack and Chou spawners in Corpse-Weeper Den (Map 11). Compare registry and census memberships, motion packet rates, and frame gaps.
- In Corpse-Weeper Den, approach a Chou placement as a guest. Check that the host creates the stock group and every same-map guest sees it. Stream the sublevel out and back and repeat. In Deep in Abyss, check the Oryx and Tsurufuri in the stock Deep supplement. During the Map 11 scripted explorer encounter, confirm the game still handles the sequence locally.
- On fresh sources, collect Ouba Leaf, pick up inactive Light Balls 3001 and 3009, and gather the Map 11 explorer backpack. Have two guests contest the same pickup, then stream out and rejoin. Check for one award, consistent removal, and consistent placed state. Active Light Balls, luminous bullet 3105, and the scripted Map 26 glass barrier at index 91 should follow their existing stock paths.
- Watch both players' stock companions move, attack, and take hits. Verify enemy hit cues and blood, and the stock Hammerbeak landing and corpse pose. Repeat the **Shift** and **A**/**D** sprint comparison. Record which client saw each action and any remaining visual mismatch.
# F6 multiplayer menu

Use copied saves with PCControls enabled. Enter gameplay and press F6. Check that the stock parchment, font, and button art render. Scroll the save and player lists separately. Close the menu with Escape and confirm movement and the pointer return to their prior state.

- Open the menu with an empty save list and check that the three taller save rows align with the four player rows. Click the first empty save slot, give it a name, and choose **Save Game**. Click the filled row and check all four actions. Duplicate it, then cancel a Delete and verify the copy is still listed. Confirm Delete and check that only the copy disappears.
- Check the menu in the desktop and 800×450 guest windows. Use a long slot name and check that its text stays inside its row. Choose **Teleport everyone** and check that a separate confirmation popup blocks the menu behind it. Start with Cancel or Escape, then repeat with Confirm. Check that **PvP on** is green on both clients and that the menu has no status footer.

- Use **Invite Friends** to open Steam's overlay and join as a guest. Verify the guest appears in both menus. While the menu is open, confirm the other player can still move.
- Use two Steam accounts that are not friends. Host a named **Public** lobby. From the other account, open **Browse Public Servers**, verify the name, player count, and PvP setting, and join. Then toggle PvP and refresh from an account outside the lobby. Check that the listing updates.
- Create an **Invite-only** lobby. Verify it stays out of the public list and that joining through a Steam invite works. Search again after the public host leaves or starts an invite-only lobby. Check that a stale row fails cleanly when joined, and that **Refresh** removes it.
- Ban the guest before starting a public lobby. On the banned account, try joining through the browser. Verify that it fails before character state is restored. Unban and retry.
- Create a named slot, move the host and guest, then load it. Confirm that both return to their saved checkpoints. Repeat from different maps in the same campaign and after reconnecting. Disconnect a guest during a load, then rejoin and check the saved location again.
- On each copied profile, note its money, health, hunger, stamina, inventory stacks and durability, selected weapon, equipment and hired companions. Save a named checkpoint, change each value, then load and compare each player's own values. Check the companion roster again after a stock map transition. Repeat after the guest leaves and rejoins.
- Save a poisoned or injured character and check that the condition and remaining duration return on load. Save while climbing and check that the log records the wall climb and restoration keeps a stock landing position. Check that teleporting a guest through the player menu moves them without applying the saved inventory or conditions.
- Teleport one guest and then the party. Try a guest on another map in the same campaign. Check that teleporting preserves health, hunger, and stamina.
- With three or fewer filled save rows and four or fewer filled player rows, neither list should wheel-scroll. Add a fourth save and check that only the save list scrolls. Repeat with five players when available.
- At both desktop and guest sizes, open a guest's dropdown from a high and a low row. Check that all four captions fit within the artwork and the dropdown opens above the row when it cannot fit below it.
- Hover and press a button that uses the stock yellow highlight. Its label should turn black for the highlight and return to light text on the dark green artwork.
- As host, click an authenticated guest. Check the four actions, the orange Kick and red Ban, outside-click dismissal, and Escape. Lower the guest's health, hunger, and stamina and give them a stock harmful condition. Heal them and verify all gauges refill and the condition clears. Repeat on your own player row, including an active Abyss Curse. Kick the guest, invite them again, then ban them and check that a new invite cannot admit them. Open **Banned list**, check the Steam name and **Unban** on the right, then unban and reconnect. Check that a ban also survives **New server**.
- Toggle PvP with both menus open. Check that the label changes and the same artwork fades between gray and green on both clients. With PvP off, a stock Pickel or Machete swing should leave the other player unharmed. Turn PvP on and test host-to-guest, guest-to-host, and guest-to-guest strikes on the host's map. Check health, hit reactions, a missed swing, an attack through a wall, and disabling the setting during a session.
- Start a new server. Check that the previous party disconnects, the named save slots are still available, and the PvP setting survives. Close and reopen the game to check persistence again.
