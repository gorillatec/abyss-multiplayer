# Test prerequisites

The standalone C++ tests in [CONTRIBUTING.md](../CONTRIBUTING.md#test) and the offline [combat checks](combat_test/README.md#commands) run from a checkout without private saves or accounts. Native game probes additionally require your licensed retail installation, matching SDK/UE4SS dependencies and disposable copied profiles. Keep experiments in `tests/temp/`.

## Optional paired live launcher

`Start-PairedLiveTest.ps1` coordinates an externally prepared Steam/Sandboxie test kit. It is not a complete setup tool, and the kit is not distributed in this checkout. Use the manual [playtest checklist](manual.md) if you do not have a compatible kit.

All installation, archive, run, guest and lock paths are explicit parameters. The kit must provide `Start-Live-Test.ps1`, `Start-Sandboxie-Guest.ps1`, `Prepare-DualClientProfile.ps1`, copied `SaveGames/Slot00.sav`, `Slot04.sav` and `System.sav`, and a `Mods` folder containing only the release-matching `AbyssMultiplayer` and `AbyssTestFramePacing` probe. The frame probe can be built separately from `tests/frame-pacing`. The host launcher must honor the `ABYSS_LIVE_*` environment variables used by the coordinator, emit `READY: copied Slot00`, and restore its staged files when the game exits. The guest launcher must accept `-Profile` and use the separate guest installation. The coordinator validates those files but cannot create or validate the implementation of external launcher scripts. Review any supplied kit before running it.

Use `-CheckOnly` with all required parameters to validate the kit and release without starting or stopping games. A normal invocation can close an already owned copied pair, stage mods and launch both clients; run it only when those sessions are available for replacement. All tests sharing a machine must use the same coordination lock. Never point fixtures at live saves.

## Evidence sharing

Logs and screenshots may contain player or account identifiers and local paths. Review selected excerpts before posting them. Keep local configuration, saves, dumps and whole result folders private. Frozen catalogue identifiers and historical observation labels describe provenance; they do not replace a new live test on your build.
