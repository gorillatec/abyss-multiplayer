# Abyss Multiplayer

This first milestone shows other players on the same playable Made in Abyss map. The host accepts movement from connected guests and sends it to clients on that map. Remote characters are visual replicas.

## Play

1. Install UE4SS v4.0.0 and use the same Abyss Multiplayer release on each PC. In Steam, choose **Manage → Browse local files**. From the folder Steam opens, go to `MadeInAbyss-BSFD\Binaries\Win64\ue4ss`. For an older flat install, go to `MadeInAbyss-BSFD\Binaries\Win64`. [Official UE4SS v4.0.0 release](https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0)
2. Download `MemberVariableLayout.ini` from your release's **Assets** or from [extras/MemberVariableLayout.ini](extras/MemberVariableLayout.ini). Copy it beside `UE4SS.dll` in the folder from step 1. If `UE4SS.log` reports a custom working directory, use that directory. If the file already exists, merge the three `[UClass]` entries. On startup with UE4SS 4.0.0, the log should show `MemberVariableLayout.ini loaded` and `UClass::ClassDefaultObject = 0x178`.
3. Extract the mod ZIP into that same UE4SS directory. For this test, run AbyssMultiplayer as the only multiplayer mod. Launch through Steam. The host presses **F6** to open the invitation dialog. The guest accepts while their game is open.
4. Load gameplay on both sides and enter the same map. Move and turn both player characters. Leaving the map hides the other player's replica. Guests use the stock interaction button when **Dismantle** or **Pick up** appears. **F8** leaves the session.

Steam names appear above nearby party members. The stock inventory and system menus keep the shared world running during multiplayer.

Living remote players block player movement through a stock-sized capsule. Players who enter at the same spot can move apart before their capsules start blocking.

A Steam lobby holds up to 16 players, including the host. On the verified retail build, the host can give all 15 guests independent stock combat proxies on the same map. The mod adds native party slots as needed, keeps stock companions in their original slots, and releases each guest's pawn when that guest leaves.

Shared encounters show up to 24 supported roaming enemies from the host world within 45 metres of a party member on the same map, or 60 metres for stock flying enemies. Living guest visuals use their stock physics assets for pawn movement collision. The supported retail build blocks guest-local creation from verified ordinary simple, reinforcement, and ambient raid spawners, including during map load and save restoration. Existing local copies are suspended when a guest shares the host's map. Scripted, event, QTE, and other unaudited encounters follow the game's local rules.

On the supported retail build, a guest's natural stock spawn sends one reliable placement request per visit after entering the stock territory. The host checks its own copy of the spawner and the guest's territory before creating a shared enemy from the stock queue. Ordinary roaming spawners can also respond to same-map guest proximity. Ambient Silkfang follows the host's stock quest conditions, and the separate story encounter stays under the original game. Supported enemies can target each admitted guest's hidden stock companion pawn. The host routes confirmed damage and web binds to the guest who took the hit.

Guest Vine-stoppers use the stock flower aiming layer. Vine-stopper seeds and ambient Silkfang strands use the host's launch and removal events. Silkfang also plays its stock shot particles from the shared attack animation. When a stock ambient strand catches a guest, the host relays the bind and release to that player's stock trap behavior.

Supported stock pickaxes and hatchets can report normal melee contact to the host. The host validates the target and swing, applies stock item damage through that guest's hidden party pawn, and shares the enemy's resulting health. Same-map players see the stock contact effect for the host's and guests' supported hits.

The host owns supported floor pickups, Hegui Fruit, ordinary gathering nodes, caught fish, and ordinary enemy carcasses. The host publishes up to 128 nearby sources, and only one player can collect each source. The guest prompt and host claim check use the stock interaction geometry. The guest sends the claim at the stock animation's contact marker and the host sends the removal and reward. Hegui Fruit uses the stock tree slot, and gathering can record the stock survey progress. Drops update their location when they move. On removal, the carcass stops accepting claims and plays the stock fade.

Shared loot stays visible through the host's death and same-map retry. Pickups resume once the host's playable pawn returns and the host can validate the native sources.

Loose items use their stock pickup disappearance. Gathering uses the host's stock mesh transition, fish use the stock fillet fade, and carcasses use the enemy death fade. Guests can use the stock excavation of an intact supported rock. Completed legacy stones use the stock fade on both peers. Map 26's three ordinary glass barriers follow the host's state. Excavation rewards come from the local stock minigame, so simultaneous attempts on the same rock can still race.

The mod writes `Mods/AbyssMultiplayer/multiplayer.log` inside the UE4SS directory. Use the [live verification checklist](tests/manual.md) for the first group test.

The host saves each guest's location, health, hunger, and stamina under `%LOCALAPPDATA%\AbyssMultiplayer\worlds\<host Steam ID>\<hello or deep>\players`. Rejoin the same host from the same campaign to restore the checkpoint. The mod loads the saved map before applying the position and gauges. Use copied game profiles for testing because the game's normal map travel can trigger its autosave.

## Architecture

| Option | Tradeoff |
| --- | --- |
| Full peer mesh | Each pair needs its own connection and agreement on map and player state. |
| Retrofit Unreal replication | Would involve adapting single-player game actors and a native runtime supplied by the game. The SDK describes reflected APIs and assets. |
| Listen server over Steam Networking Sockets | One host can enforce visibility and relay guest state. Steam handles connection setup. The transport has a small message API. |

The mod uses the listen server. The UE4SS game bridge reads the playable map through the SDK's `LibLevel::GetMapIdByName` contract and owns remote visuals. The session owns presence and pose messages. The Steam adapter owns invitations and connections. Stable player IDs remain independent of connection handles.

Map entry, travel, appearance, and disappearance are reliable messages. Stock outfits, held-item meshes, active action sequences, and supported cosmetic emitters are sent on entry or when they change. Remote clients attach items, play action poses and supported action sounds, and simulate stock particles locally. Movement uses position, yaw, and velocity up to 60 times per second while moving. Sequence numbers filter late snapshots. The game bridge buffers poses for interpolation on game frames and predicts briefly from velocity when a fresh sample is late. A reliable final pose settles a stopped visual.

This build ends the session when the host leaves. Future host migration can add authority transfer and a state checkpoint to the session. State history and reconciliation can be added as the mod gains host-simulated interactions. Those changes can use the existing game bridge and transport interfaces.

## Build

Use Visual Studio 2022 17.13 or later with x64 MSVC, CMake 3.22 or later, and the supplied Made in Abyss Modding Kit. Use the UE4SS v4.0.0 source with its pinned submodules, the matching `UE4SS.lib`, fmt 11.2.0, Zydis 4.1.1 with Zycore, and the Steamworks SDK. Keep the Steamworks import library and redistributable from the same SDK version.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DMIA_SDK_DIR="<MadeInAbyssModdingKit directory>" `
  -DUE4SS_SDK="<matching RE-UE4SS checkout>" `
  -DUE4SS_LIBRARY="<path to UE4SS.lib>" `
  -DFMT_SDK="<fmt 11.2.0 source directory>" `
  -DZYDIS_SDK="<Zydis checkout including Zycore>" `
  -DSTEAMWORKS_SDK="<Steamworks SDK directory>" `
  -DSTEAM_API_DLL="<path to steam_api64.dll>"
cmake --build build --config Release
cmake --install build --config Release --prefix dist/AbyssMultiplayer
```

Tests are developed under `tests/` and built separately. The CMake install target stages only the runtime files.
