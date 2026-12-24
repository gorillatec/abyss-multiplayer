# Abyss Multiplayer

Play *Made in Abyss: Binary Star Falling into Darkness* with friends through Steam. Each game supports up to 16 players, including the host.

Back up your saves before playing. The mod is still in testing, and story events can overwrite your autosave.

## Install

1. Download the mod ZIP from [Releases](https://github.com/gorillatec/abyss-multiplayer/releases). Everyone needs the same version.
2. Install [UE4SS 4.0.0](https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0) unless your release specifies another version.
3. In Steam, right-click the game and choose **Manage → Browse local files**. Open `MadeInAbyss-BSFD\Binaries\Win64`.
4. Extract the ZIP where you see `UE4SS.dll`. This may be in `Win64` or `Win64\ue4ss`.
5. Put [MemberVariableLayout.ini](extras/MemberVariableLayout.ini) beside `UE4SS.dll`. If the file already exists, merge the three `[UClass]` entries.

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
