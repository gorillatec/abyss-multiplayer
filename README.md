
# Abyss Multiplayer

Play *Made in Abyss: Binary Star Falling into Darkness* through Steam. Host an invite-only lobby or join a public one. A lobby holds up to 16 players, including the host. The mod is still in testing, so back up your saves before playing.

## Install

1. Download the mod ZIP and `MemberVariableLayout.ini` from the release assets. Use the same mod version on every PC. [Releases](https://github.com/gorillatec/abyss-multiplayer/releases)
2. Install UE4SS 4.0.0. If you’re using an older mod release, check its notes for the loader version. [UE4SS 4.0.0](https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0)
3. In Steam, open **Manage → Browse local files** and go to `MadeInAbyss-BSFD\Binaries\Win64`. Use the folder that contains `UE4SS.dll`. With UE4SS 4.0.0, it can be directly in `Win64` or in its `ue4ss` subfolder.
4. Extract the mod ZIP into the folder with `UE4SS.dll`. Copy `MemberVariableLayout.ini` there too. If you already have that file, merge the three `[UClass]` entries. If `UE4SS.log` lists a custom working directory, put the INI there. [Layout file](extras/MemberVariableLayout.ini)

## Play

1. Launch through Steam and enter gameplay. Press **F6** or select **Multiplayer Options** in the game's Settings to open the multiplayer controls. Accept a Steam invite with the game open, or use **Browse Public Servers** while outside a lobby. The browser shows compatible lobbies with open slots, their names, player counts, and PvP settings. Select a server to join.
2. Load the same campaign and meet on the same map. You can fight supported roaming enemies and share loot such as ground pickups, Broken Mail Balloons, unlit Light Balls, explorer backpacks, and carcasses. Use the game’s usual interaction prompts. Some scripted encounters still play separately.
3. Use **Leave** in the menu or press **F8**. If the host leaves, the session ends.

You can see companions that other players bring to the same map. Each companion stays with the player who brought them.

In Deep in Abyss, a Corpse-Weeper can swoop down, catch a player or their companion in its talons, and climb. Shoot the carrying bird to free the captive. They fall from their current height.

The host can enable **Carry fallen allies** in F6. A bird can then take a recently fallen player or companion. The body swings from the talons using its stock physics, and the player can respawn independently.

If the player simulating a map dies, the party keeps the shared enemy roster through a same-map retry. The mod retains living animals’ IDs and matches returning stock encounters to restore their health and position.

Legacy ore deposits, including the wall ores in Netherworld Gate, use the host's placements. Guests can excavate an in-range deposit with a stock pickaxe. The host rolls the stock reward and grants it once to the player who mines the deposit.

The host saves player checkpoints by Steam account. They include location, facing, health, hunger, stamina, money, backpack contents, storage and key items, item durability, equipment, the selected weapon or tool, and hired companions. Poison, numbness, and limb injuries include their remaining duration. Rejoin the same host in the same campaign to restore your checkpoint.

### Host controls

The menu shows three save rows and four player rows. Filled rows beyond those counts are available by scrolling.

- **New save** captures the party's checkpoints. You can also click the first empty slot and choose **Save Game**. Click a filled slot for **Save Game**, **Load Game**, **Duplicate**, or **Delete**. Delete asks for confirmation and keeps a recoverable copy on disk.
- Click a guest to open **Teleport to me**, **Heal**, **Kick**, and **Ban**. Teleporting requires a loaded character in the same campaign. Click your own player row to heal yourself. Heal refills a living character's health, stamina, and hunger and clears stock harmful conditions.
- Use **Teleport everyone** to bring over all eligible guests. Use **Banned list** near **Leave** to review bans and unban players. Bans follow Steam accounts across the host's lobbies and game restarts.
- **PvP** enables combat with the stock Pickel and Machete while players share the host's map. It starts off by default and the host's choice is remembered across lobbies. The same artwork fades between gray for **PvP off** and green for **PvP on**.
- Use **New server** to host a **Public** or **Invite-only** lobby. Starting a new one disconnects the current party. Named save slots stay available. **Invite Friends** opens Steam's invite dialog and creates an invite-only lobby if you have no lobby yet.

Checkpoints record active Abyss Curse and wall-climb states. A saved climb resumes at a stock landing position. The game reassesses the curse during play and rebuilds hired companions during normal map loading. Story and quest progression remain in the stock campaign save.

## Troubleshooting

- If the game crashes before the title screen with UE4SS 4.0.0, check `UE4SS.log` for `MemberVariableLayout.ini loaded` and `UClass::ClassDefaultObject = 0x178`.
- If you can’t see your party, check that everyone is using the same mod release and is on the same map in the same campaign.
- When reporting a bug, include the mod and UE4SS versions, the map, whether it happened to the host or a guest, and steps to reproduce it. The multiplayer log is at `Mods/AbyssMultiplayer/multiplayer.log` inside the UE4SS directory. For startup crashes, include `UE4SS.log`. [Open an issue](https://github.com/gorillatec/abyss-multiplayer/issues/new)

## Contributing

Bug fixes, documentation, and test reports are welcome. Fork the repo and open a pull request against `main`. A maintainer reviews and approves contributions before merging. [Build and contribution guide](CONTRIBUTING.md)

Note: AI has been used to help develop this project.
