# Abyss Multiplayer

Play *Made in Abyss: Binary Star Falling into Darkness* with friends through Steam. Each game supports up to 16 players, including the host.

Back up your saves before playing. The mod is still in testing, and story events can overwrite your autosave.

## Install

**First time on Steam?** Close the game. Everyone in the lobby needs the same mod version.

1. [Download the v0.2.0 Drag-and-Drop ZIP](https://github.com/gorillatec/abyss-multiplayer/releases/download/v0.2.0/AbyssMultiplayer-v0.2.0-Drag-and-Drop.zip) and extract it. UE4SS and emotes are included.
2. In Steam, right-click the game → **Manage → Browse local files**.
3. Drag the extracted **`MadeInAbyss-BSFD`** folder into the **`MadeInAbyss-BSFD`** folder Steam opened. Drop it beside `MadeInAbyss.exe` and merge the folders.

Launch through Steam and press **F6** to open Multiplayer.

<details>
<summary>Already using UE4SS or Vortex?</summary>

**UE4SS 4.0.0** · Keep your loader and settings. Inside the extracted `MadeInAbyss-BSFD` folder, copy these parts only.

- Copy `Content` into the game’s inner `MadeInAbyss-BSFD` folder, beside `Binaries`. The emote file goes in `Content\Paks\~mods\AbyssMultiplayerEmotes_P.pak`.
- From `Binaries\Win64`, copy `Mods` and `MemberVariableLayout.ini` beside your active `UE4SS.dll` in `Win64` or `Win64\ue4ss`. If you use a custom layout, merge the three `[UClass]` entries.

**Vortex** · Add the [Vortex installer](https://github.com/gorillatec/abyss-multiplayer/releases/download/v0.2.0/Abyss-Multiplayer-Vortex-Installer-1.1.0.zip) under **Extensions**, restart Vortex, then install and deploy UE4SS and the main mod through Vortex. [Vortex setup guide](https://github.com/gorillatec/abyss-multiplayer/blob/v0.2.0/extras/vortex/README.txt)

</details>

## Play

Launch the game through Steam. Select **Multiplayer** or press **F6**.

- **Host** a game with **New Server** or **Load Server**, then choose **Invite Friends**.
- **Join** through a Steam invite or select a public server from the list.
- **Leave** with **F8**. If the host leaves, the session ends.

Choose the same campaign and meet on the same map. You can fight enemies and gather items together. Some story events still play separately.

On older releases, **F6** opens Steam invites directly.

## Troubleshooting

If the game crashes on startup, check that `UE4SS.log` shows `MemberVariableLayout.ini loaded`. If UE4SS uses a custom working directory, put the INI there.

[Report a bug](https://github.com/gorillatec/abyss-multiplayer/issues/new) with the map, your mod and UE4SS versions, whether you were hosting or joining, and what happened. The mod log is in `Mods\AbyssMultiplayer\multiplayer.log`. Before sharing a log, remove account identifiers, player names and local paths. Share only the relevant excerpt and keep saves and credentials private.

## Contributing

Pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for build instructions. A maintainer reviews and approves changes before merging them into `main`.

Note: AI has been used to help develop this project.

## License

You can reuse, modify and redistribute the public code and builds under the [Abyss Multiplayer License](LICENSE). Credit **Abyss Multiplayer by GorillaTec**, link to [the original project](https://github.com/gorillatec/abyss-multiplayer) and identify your changes. Get GorillaTec’s written approval first if you want to change or omit the credit or link. Never claim someone else’s work as your own.
