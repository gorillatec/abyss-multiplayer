# Abyss Multiplayer releases

For each new mod version, commit its source, push the update to GitHub, and create a GitHub Release. Tag the commit that matches the build and attach the runtime ZIP. Attach `extras/MemberVariableLayout.ini` separately and explain that it belongs beside the active `UE4SS.dll`, normally in `Win64\ue4ss` or in `Win64` for older flat installs. Keep the release notes short and use plain language to explain what changed, how to install it, and what to try in-game. Mention any gameplay check still pending.

Keep tests under `tests/` and one-off experiments under `tests/temp/`. Package only the mod's runtime files. Use a separate Git worktree for changes when the user is editing in VS Code.

For a two-client test on the same PC, run `tests/Prepare-DualClientProfile.ps1` for each copied profile and pass its window positions to the game.

After publishing a new mod version, refresh the two dedicated Lily test clients with `tests/local-playtest/Start.ps1` on a configured machine. The paired launcher uses copied saves, keeps the 60 FPS test helper, and requires both clients to pass startup checks. Leave VS Code open.
