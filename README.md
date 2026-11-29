# Abyss Multiplayer

This first milestone shows other players on the same playable Made in Abyss map. The host accepts movement from connected guests and sends it to clients on that map. Remote characters are visual replicas.

## Play

1. Extract the release ZIP into the game's inner `MadeInAbyss-BSFD/Binaries/Win64` directory, beside `MadeInAbyss-Win64-Shipping.exe`. Use the UE4SS v3.0.1 beta loader at commit `d935b5b` and the same release on each PC.
2. For this test, run AbyssMultiplayer as the only multiplayer mod. Launch the game through Steam. The host presses **F6** to open the invitation dialog. The guest accepts the Steam invite while their game is open.
3. Load gameplay on both sides and enter the same map. Move and turn both player characters. Leaving the map hides the other player's replica. Guests use the stock interaction button when **Dismantle** or **Pick up** appears. **F8** leaves the session.

Steam names appear above nearby party members. The stock inventory and system menus keep the shared world running during multiplayer.

Shared encounters show up to 24 supported roaming enemies from the host world within 45 metres of a party member on the same map, or 60 metres for stock flying enemies. The supported retail build blocks guest-local creation of ordinary roaming mobs as soon as the Steam host connects, including during map load and save restoration. This covers ordinary simple and reinforcement spawners plus the audited ambient raids in Map04 and Map07. Existing local enemies are suspended when a guest shares the host's map. Scripted, event, QTE, and other unaudited encounters follow the game's local rules.

While hosting on the supported retail build, the stock game creates a queued roaming enemy only when a same-map guest enters its spawner's territory. Connect before either player enters the field to test load-time suppression. Ordinary Man-toyers, Vine-binders, and Stingers in Map04 or Map07 can target one nearby guest through a hidden stock party pawn. The host forwards confirmed damage to that guest. The guest's Man-toyer replica uses the game's physics asset for pawn movement collision.

Supported stock pickaxes and hatchets can report normal melee contact to the host. The host validates the target and swing, applies stock item damage through that guest's hidden party pawn, and shares the enemy's resulting health.

The host owns ordinary enemy carcasses and verified stock drops backed by the game's saved dropped-item records. Only one player can collect each shared source. Guests display host loot, suppress their local copies of those two families while on the shared map, and receive the stock reward in their backpack. Authored gathering and quest pickups follow the game's local rules.

The mod writes `Mods/AbyssMultiplayer/multiplayer.log` in the Win64 directory. Use the [live verification checklist](tests/manual.md) for the first group test.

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

Use Windows x64 MSVC, CMake 3.20 or later, the supplied Made in Abyss Modding Kit, the pinned UE4SS headers and matching import library, the matching Zydis dependencies, and the Steamworks SDK. Keep the Steamworks import library and redistributable from the same SDK version.

```powershell
cmake -S . -B build -A x64 `
  -DMIA_SDK_DIR="<MadeInAbyssModdingKit directory>" `
  -DUE4SS_SDK="<matching RE-UE4SS checkout>" `
  -DUE4SS_LIBRARY="<path to UE4SS.lib>" `
  -DZYDIS_SDK="<Zydis checkout including Zycore>" `
  -DSTEAMWORKS_SDK="<Steamworks SDK directory>" `
  -DSTEAM_API_DLL="<path to steam_api64.dll>"
cmake --build build --config Release
cmake --install build --config Release --prefix dist/AbyssMultiplayer
```

Tests are developed under `tests/` and built separately. The CMake install target stages only the runtime files.
