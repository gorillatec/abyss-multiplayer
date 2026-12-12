
# Abyss Multiplayer

Play *Made in Abyss: Binary Star Falling into Darkness* through Steam. Host an invite-only lobby or join a public one. A lobby holds up to 16 players, including the host.

**Save warning** — Use a separate save folder for multiplayer testing. The game can still write a numbered autosave during story events. Back up your campaign saves before playing.

## Install

1. Download the mod ZIP and `MemberVariableLayout.ini` from the release assets. Use the same mod version on every PC. Everyone needs v0.1.108 to join a v0.1.108 lobby because companion appearance and animation data changed. [Releases](https://github.com/gorillatec/abyss-multiplayer/releases)
2. Install UE4SS 4.0.0. If you’re using an older mod release, check its notes for the loader version. [UE4SS 4.0.0](https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0)
3. In Steam, open **Manage → Browse local files** and go to `MadeInAbyss-BSFD\Binaries\Win64`. Use the folder that contains `UE4SS.dll`. With UE4SS 4.0.0, it can be directly in `Win64` or in its `ue4ss` subfolder.
4. Extract the mod ZIP into the folder with `UE4SS.dll`. Copy `MemberVariableLayout.ini` there too. If you already have that file, merge the three `[UClass]` entries. If `UE4SS.log` lists a custom working directory, put the INI there. [Layout file](extras/MemberVariableLayout.ini)

## Play

1. Choose **Multiplayer** at the top of the title screen or pause menu, or press **F6**. The menu highlights **Join** when a server is available. **Join Invite** accepts a pending Steam invite. For a public server, select it on the right and confirm **Join**.
2. Joining loads your character for that server, even if you're already playing. Save any single-player progress before switching. New Deep in Abyss characters start at Belchero Orphanage with your Steam name and a randomized appearance. You can edit the name up to 32 characters and change your appearance before confirming. Talk to Nat or Shiggy to receive **Into the Abyss** before your first descent.
3. Meet on the same map in the same campaign. You can fight supported roaming enemies and share loot such as ground pickups, Broken Mail Balloons, unlit Light Balls, explorer backpacks, and carcasses. Use the game’s usual interaction prompts. Some scripted encounters still play separately.
4. Once connected, press **F6** to see the party. **Back** closes the menu. **Leave Lobby** or **F8** returns you to the title screen. If the host leaves, everyone returns to the title screen. During a cutscene or character creation, the last completed save is kept.

Use the mouse or the game's menu controls. The default keyboard bindings are **W A S D** to move, **Enter** to select, and **Space** or **Backspace** to go back. **Escape** dismisses the topmost dialog or page.

You can see companions that other players bring to the same map. Each companion stays with the player who brought them.

### Ozen's challenge

In **Deep in Abyss**, each player needs the challenge available on their own save. Meet in Ozen's room at the Seeker Camp and talk to her on each game. Let both games finish the move to the arena. The host runs the fight and handles the finishing prompt. Guests can join in with melee attacks and share the boss's health bar.

This is the first supported boss encounter. Some attacks still target the host. The separate Hello Abyss fight with Reg stays local. Teleporting to the arena alone doesn't start the quest.

In Deep in Abyss, a Corpse-Weeper can swoop down, catch a player or their companion in its talons, and climb. Shoot the carrying bird to free the captive. They fall from their current height.

The host can enable **Carry fallen allies** in F6. A bird can then take a recently fallen player or companion. The body swings from the talons using its stock physics, and the player can respawn independently.

If the player simulating a map dies, the party keeps the shared enemy roster through a same-map retry. The mod retains living animals’ IDs and matches returning stock encounters to restore their health and position.

Legacy ore deposits, including the wall ores in Netherworld Gate, use the host's placements. Guests can excavate an in-range deposit with a stock pickaxe. The host rolls the stock reward and grants it once to the player who mines the deposit.

The host saves player checkpoints by Steam account. They include location, facing, health, hunger, stamina, money, backpack contents, storage and key items, item durability, equipment, the selected weapon or tool, and hired companions. Poison, numbness, and limb injuries include their remaining duration. Rejoin the same host in the same campaign to restore your checkpoint.

### Host controls

- **New Server** starts fresh in a public or invite-only lobby. To copy a world, choose **Load Server**, select a world and choose **Duplicate**. The list shows your most recently hosted worlds first.
- Use **Load Server** for hosted worlds and **Continue** for ordinary campaign saves. The party's health bars, overhead names and map icons hide during story scenes.
- While hosting, open **F6** for **Invite Friends**, **Checkpoints**, and the player list. **Options** lets you change visibility, set PvP, or switch worlds. You can also use the **Multiplayer Options** tab in the game's Settings.
- Under **Checkpoints**, enter an optional name and choose **New Save** to save the party. You can also click the first empty slot and choose **Save Game**. Click a filled slot for **Save Game**, **Load Game**, **Duplicate**, or **Delete**. Delete asks for confirmation and keeps a recoverable copy on disk.
- Select a player and choose **Teleport to player** to go to them, or **Teleport to me** to bring them to you. Both characters must be in the same campaign. Each keeps their own gear and stats.
- **Heal** refills health, stamina and hunger and clears harmful conditions on a living player. Pick your own row to heal yourself.
- Choose **Make Admin** to give a guest party controls until they disconnect or you select **Remove Admin**. Admins can heal anyone and teleport to anyone. They can bring, kick or ban regular guests. **Teleport everyone** brings eligible guests to the admin who uses it. Only the host can grant roles, unban players, change settings or manage saves.
- Open **Options** to **Teleport everyone** or review the **Banned list**. Bans follow Steam accounts across the host's lobbies and game restarts.
- Set **PVP** to **Enabled** for normal and charged Pickel and Machete attacks against other players and their companions on the host's map. PvP starts disabled and remembers the host's choice.
- Hitting someone or their companion makes their companions fight you and your party for **10 seconds**. Another player hit restarts that party's timer. Companion counterattacks don't extend it. Switch PvP off to stop retaliation.
- **Invite Friends** opens Steam's invite dialog. When you open it without a lobby, the mod creates an invite-only world first.

Checkpoints record active Abyss Curse and wall-climb states. A saved climb resumes at a stock landing position. The game reassesses the curse during play and rebuilds hired companions during normal map loading. Story and quest progression remain in the stock campaign save.

## Troubleshooting

- If the game crashes before the title screen with UE4SS 4.0.0, check `UE4SS.log` for `MemberVariableLayout.ini loaded` and `UClass::ClassDefaultObject = 0x178`.
- If you can’t see your party, check that everyone is using the same mod release and is on the same map in the same campaign.
- When reporting a bug, include the mod and UE4SS versions, the map, whether it happened to the host or a guest, and steps to reproduce it. The multiplayer log is at `Mods/AbyssMultiplayer/multiplayer.log` inside the UE4SS directory. For startup crashes, include `UE4SS.log`. [Open an issue](https://github.com/gorillatec/abyss-multiplayer/issues/new)

## Contributing

Bug fixes, documentation, and test reports are welcome. Fork the repo and open a pull request against `main`. A maintainer reviews and approves contributions before merging. [Build and contribution guide](CONTRIBUTING.md)

Note: AI has been used to help develop this project.
