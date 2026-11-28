# Same-map multiplayer verification

Use matching builds, separate online Steam accounts, and copied test profiles. For the first end-to-end test, play in the same area of the same game mode and use one host and one guest.

| Check | Pass condition |
| --- | --- |
| Invite | The guest accepts the host's Steam invite while the game is open. Both clients connect under App ID `1324340`. |
| Same map | Both logs show the same local map key. Both players see a replica of the other player. |
| Movement | Move and turn from both sides. The other game updates the replica's position and facing. |
| Stationary | Both players stop. The replicas settle at the latest positions. |
| Different maps | Travel on one client only. Both clients remove the other player's replica. |
| Rejoin map | Enter the same map again. Both clients show the peer at their current position. |
| Leave | Press F8 on the guest. The host removes the guest replica. |
| Restore location | Move the guest to a clear spot, leave the session, then reconnect from a different map in the same campaign. The guest loads the saved map and returns to the saved spot. Repeat after restarting the host. |
| Remote outfit | Wear different stock outfits and backpacks on the two players. Each window shows the other player's own outfit. Replace one backpack and verify the existing replica updates. |
| Held item | Equip, swap, and put away stock tools in each window. The other player sees the replacement mesh on the correct hand socket. |
| Stock action | Swing a held tool or use an item, and repeat the same action. The remote pose restarts for each action and resumes locomotion afterward. |
| Cosmetic effects | Eat an item, swing a machete, and run on ground that produces stock footstep dust while the other player watches. Verify that the matching particles and trail appear and clear cleanly. |

After the two-player test, repeat the movement, travel, and leave cases with multiple guests. Keep the host session active as one guest travels or disconnects. For later performance checks record player count, host frame time, and send queue growth.

## Two games on one PC

Build the separate `tests/frame-pacing` CMake project with the SDK paths from the main build. In the test kit, put its `main.dll` in `Mods/AbyssTestFramePacing/dlls` and put an empty `enabled.txt` in `Mods/AbyssTestFramePacing`. Add `-AbyssTestFramePacing` to each copied-profile launch, alongside `-SaveToUserDir`.

Load a playable map on each client. This helper applies a 60 FPS cap through the game's settings, and `Mods/AbyssTestFramePacing/frame-pacing.log` reports game ticks while each window is focused or unfocused. To check rendered FPS, switch focus while both windows are visible and watch the FPS counter.
