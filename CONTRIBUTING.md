# Contributing to Abyss Multiplayer

Fork the repository, make your changes on a branch, and open a pull request against `main`. A maintainer reviews and approves contributions before merging. For a larger change, start with an issue so we can discuss the scope. [Open an issue](https://github.com/gorillatec/abyss-multiplayer/issues/new)

In your pull request, explain what changed and how you tested it. For gameplay changes, say what you checked on the host and guest and include any remaining issues. Keep test code in `tests/` and one-off experiments in `tests/temp/`.

## Build the mod

Use Visual Studio 2022 17.13 or later with x64 MSVC, CMake 3.22 or later, and the Made in Abyss Modding Kit. You’ll need the UE4SS 4.0.0 source with its pinned submodules and matching `UE4SS.lib`, fmt 11.2.0, Zydis 4.1.1 with Zycore, and the Steamworks SDK. The Steamworks import library and `steam_api64.dll` should come from the same SDK version.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DMIA_SDK_DIR="<MadeInAbyssModdingKit directory>" `
  -DUE4SS_SDK="<matching RE-UE4SS checkout>" `
  -DUE4SS_LIBRARY="<path to UE4SS.lib>" `
  -DFMT_SDK="<fmt 11.2.0 source directory>" `
  -DZYDIS_SDK="<Zydis checkout including Zycore>" `
  -DSTEAMWORKS_SDK="<Steamworks SDK directory>" `
  -DEMOTE_PAK="<path to AbyssMultiplayerEmotes_P.pak>" `
  -DSTEAM_API_DLL="<path to steam_api64.dll>"
cmake --build build --config Release
cmake --install build --config Release --prefix dist/AbyssMultiplayer
```

The install step stages the mod with the generated `Mods/AbyssMultiplayer/enabled.txt` marker that UE4SS uses. For local installation, follow the [README](README.md#install).

For an emote-enabled build, generate the original sequences in `extras/emotes` and pass the cooked pack to CMake. A DLL-only build can omit this option. Release ZIPs must include the pack.

Package the Vortex installer separately with `extras/vortex/index.js`, `info.json`, `README.txt` and the root `LICENSE` together at the ZIP root. Test it with `node tests/vortex_updates.js`. Passing a game root as the last argument also exercises installation against the deployed UE4SS files without writing to the installation.

## Lua add-on networking

Start Abyss Multiplayer before your Lua add-on in the UE4SS `mods.txt` load order. Your add-on can open a channel when the shared API is available. Use a name under your own namespace and increase the channel version when its message format changes.

```lua
local mp = AbyssMultiplayer
local channel = mp and mp.ApiVersion == 1 and mp.OpenChannel("yourname.yourmod", 1)
```

| Call | Result |
| --- | --- |
| `OpenChannel(name, version)` | Returns a channel or `nil`. Names are lowercase, dot-separated, and up to 64 characters. Segments start with a letter or digit and may contain hyphens or underscores. Channel versions are integers from 1 to 65535. |
| `channel.Status()` | Returns `role, localPeer, hostPeer, scope, ready`. Peer IDs and scope are decimal strings. Role is `idle`, `host`, or `guest`. Host readiness means the local map can accept channels. Learn which individual peers are ready from `Poll()`. Reset add-on session state when scope changes. |
| `channel.Send(peer, kind, payload)` | Returns whether the message entered the local queue. Guests send `intent` only to the host. The host sends `snapshot` to one negotiated guest at a time. Payloads are 1 to 2,048 bytes of printable ASCII. |
| `channel.Poll()` | Returns `kind, peer, appearance, x, y, z, payload` or `nil` when empty. Drain this regularly for `ready`, `left`, and incoming messages. The peer ID comes from Steam, and the pose is the latest accepted co-op position. |

Only peers with the same channel version on the same playable map, level, and campaign exchange messages. Channels close with their Lua mod. Up to eight local channels share a bounded reliable queue. Use channels for discrete actions and state changes. Validate incoming payloads and gameplay rules in the host add-on.

## Test

Run the standalone tests from the repository root.

```powershell
cmake -S tests/session -B tests/build -G "Visual Studio 17 2022" -A x64
cmake --build tests/build --config Release
ctest --test-dir tests/build -C Release --output-on-failure
```

For offline combat catalogue validation and Python regressions, see [the combat runner](tests/combat_test/README.md). Those offline commands require no game installation or local configuration. Optional asset audit rebuilds need your own retail extraction. See [test prerequisites](tests/README.md) for the paired launcher and other probes.

Use copied saves for in-game testing. Follow the [manual playtest checklist](tests/manual.md) for Steam invites, map changes, and shared gameplay. Larger groups still need live testing.

## Before sharing

Review `git diff --cached` and run `python -B tests/check_public.py` to screen the Git index. Add `--since origin/main` before pushing to check new commits and their email metadata too. Check your Git author name separately. GitHub offers a [no-reply address](https://docs.github.com/en/account-and-profile/reference/email-addresses-reference) for public commits.

Keep personal details, local paths, credentials, copied saves and raw test results private. Use relative paths or configuration placeholders in examples. The check covers common patterns only. Review release archives, crash reports and screenshots separately before sharing.

## Release ZIP

Build the Release configuration, then run `cmake --build build --config Release --target PACKAGE`.
Use the generated ZIP as the release asset. It includes the project license under
`Mods/AbyssMultiplayer/LICENSE`. Upload `extras/MemberVariableLayout.ini` separately.
The Nexus workflow checks the packaged license against the release tag before upload.
