# Abyss Multiplayer

Play *Made in Abyss: Binary Star Falling into Darkness* with friends through Steam. Each game supports up to 16 players, including the host.

Back up your saves before playing. The mod is still in testing, and story events can overwrite your autosave.

## Install

1. Download the mod ZIP from [Releases](https://github.com/gorillatec/abyss-multiplayer/releases). Everyone needs the same version.
2. Install [UE4SS 4.0.0](https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0) unless your release specifies another version.
3. In Steam, right-click the game and choose **Manage → Browse local files**. Open `MadeInAbyss-BSFD\Binaries\Win64`.
4. Copy the ZIP’s `Mods` folder next to `UE4SS.dll` in `Win64` or `Win64\ue4ss`.
5. Copy `Content` from the ZIP into `MadeInAbyss-BSFD`, beside `Binaries`. The emote pack belongs in `Content\Paks\~mods`.
6. Put [MemberVariableLayout.ini](extras/MemberVariableLayout.ini) beside `UE4SS.dll`. If the file already exists, merge the three `[UClass]` entries.

### Updates

The lower-left corner of the title screen shows the installed version. A newer release adds a short notice there. The game never downloads or installs an update.

- **GitHub** builds check the public latest-release redirect once per launch. The request contains no Steam, chat or save data. To skip the check, leave the mod’s `enabled.txt` file empty.
- **Vortex** users should update from the Mods tab and deploy. The Abyss Multiplayer Installer 1.1 or later checks the enabled Nexus file through Vortex and saves the latest version number locally. Reinstall the main file through Vortex once after upgrading the installer.
- **Nexus Mods** builds only read that local version number. Without Vortex, check the Files tab on Nexus Mods.

## Play

Launch the game through Steam. Select **Multiplayer** or press **F6**.

- **Host** a game with **New Server** or **Load Server**, then choose **Invite Friends**.
- **Join** through a Steam invite or select a public server from the list.
- **Leave** with **F8**. If the host leaves, the session ends.

Choose the same campaign and meet on the same map. You can fight enemies, gather items and light the way for one another with helmet lamps. Some story events still play separately.

When the host starts a supported Deep boss fight, look under the minimap. Press **Y** to join or **N** to dismiss the invitation. The alert fades after 15 seconds. You can still choose **Join Fight** from **F6** while the encounter is active. If you arrive on the same map without the quest, you can help fight without advancing your own story.

In Ozen’s Deep challenge, a lethal hit puts you **Downed** while another human is still fighting inside the barrier. The local health gauge can show 1 HP during this state. The fight continues until Ozen loses or the last fighter falls or leaves. Companions and players outside the arena do not count. Ozen can block or evade attacks. A blocked weapon contact shows a spark and deals no damage.

Everyone in the lobby should use the same mod version. The upper-left HUD shows the other players and your own companions. If a player dies, their surviving companions can help someone nearby until their owner respawns.

The party shares 99 manual stamp slots. Adding or removing a smile, diamond or skull updates the minimap for players on that map without opening Tab. Quest markers and exploration progress stay personal.

On older releases, **F6** opens Steam invites directly.

### Party chat

Press **Enter** during play, type a message and press **Enter** to send it to the lobby. **Esc** discards the draft. Chat follows the party between maps. Open chat and scroll or use **Page Up** and **Page Down** to read the last 100 messages.

Use **Multiplayer → Options → Chat Settings** to show or hide chat, adjust background transparency and choose how long messages stay visible. Use left or right on a value, or click to cycle. Changes apply only to your game. The feed fades after 10 seconds by default. It stays open while you type or read history.

The **host** keeps a UTF-8 log of sent messages in `%LOCALAPPDATA%\AbyssMultiplayer\ChatLogs`, one file per session. The log contains timestamps, display names and messages. Guests keep only the in-game history until they leave. Hiding your own chat does not turn off the server log. Keep transcripts private.

### Emotes

Stand still on the ground. Hold **B**, point at a gesture and release, or tap **B** to keep the wheel open. Click a gesture, press **1–8**, or select with the arrow keys and press **Enter**. Right-click or press **Esc** to cancel. Players on the same map see the gesture you choose.

## Saving in multiplayer

- A **Mail Balloon** saves each connected player's own position and character, even across different maps. The player using the balloon chooses one of four slots. Others receive an automatic checkpoint and keep their personal slots.
- Entering a new map or teleporting updates only the player who moved.
- Leaving with **F8** sends your latest checkpoint to the host. If the connection drops, the host keeps the most recent state it received. Changes still in transit can be lost.
- Saving a named checkpoint on a hosted server captures the native world, shared rope placements and stamps, and the host's current character. Other players keep their own checkpoints, including guests who have already left.
- Loading a world checkpoint reloads the map even when everyone is already there. The native game can reposition surviving creatures as it rebuilds their spawns. Older slots are labeled **Load players only?** because they lack a world save.
- A defeated guest keeps their pending destination during the defeat sequence. Once the Retry menu is ready, the game can resume that character and load the selected checkpoint. Let both transitions finish.
- Closing the server normally saves the connected party. Walking alone does not move a saved checkpoint.

For a named archive of everyone's current progress, use a Mail Balloon first, then save the archive.

## Troubleshooting

If the game crashes on startup, check that `UE4SS.log` shows `MemberVariableLayout.ini loaded`. If UE4SS uses a custom working directory, put the INI there.

[Report a bug](https://github.com/gorillatec/abyss-multiplayer/issues/new) with the map, your mod and UE4SS versions, whether you were hosting or joining, and what happened. The mod log is in `Mods\AbyssMultiplayer\multiplayer.log`. Before sharing a log, remove account identifiers, player names and local paths. Share only the relevant excerpt and keep saves and credentials private.

## Contributing

Pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for build instructions. A maintainer reviews and approves changes before merging them into `main`.

Note: AI has been used to help develop this project.

## License

You can reuse, modify and redistribute the public code and builds under the [Abyss Multiplayer License](LICENSE). Credit **Abyss Multiplayer by GorillaTec**, link to [the original project](https://github.com/gorillatec/abyss-multiplayer) and identify your changes. Get GorillaTec’s written approval first if you want to change or omit the credit or link. Never claim someone else’s work as your own.
