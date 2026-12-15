# Stock discovery probe

This standalone UE4SS 4.0.0 test compares the live stock gimmick and spawner registries with the actor census used by the multiplayer mod. It observes actors and loaded assets without changing gameplay state or loading assets. Keep it in an isolated test installation with a copied profile.

## Build and capture

Configure `tests/stock-discovery` with the same dependencies as the main project. See [CONTRIBUTING.md](../../CONTRIBUTING.md) for the SDK and toolchain settings. Configure it into `tests/temp/stock-discovery-build` with `cmake -S tests/stock-discovery -B tests/temp/stock-discovery-build` followed by the same generator, architecture and `-D` dependency arguments shown there. Build the test target separately.

```powershell
cmake --build tests/temp/stock-discovery-build --config Release --target stock_discovery_probe
```

1. Place the generated `Release/main.dll` in `Mods/AbyssTestDiscovery/dlls/` under the active UE4SS directory. Add an empty `enabled.txt` in `Mods/AbyssTestDiscovery/`. The test uses the same retail `MemberVariableLayout.ini` as the mod.
2. Launch the isolated game with `-AbyssTestDiscovery -SaveToUserDir -UserDir="C:\path\to\copied profile"`. These can be included in the Steam launch arguments. The test requires all three arguments and an existing absolute profile directory. Keep `HookAActorTick=1` and `HookBeginPlay=1` in `UE4SS-settings.ini` for both capture modes.
3. Enter the area of interest and press **Ctrl+F11** while the game has focus. This records two immediate comparisons and watches for relevant stock actors beginning play in the same world for five seconds. Continue moving through the area if you want to capture streamed actors. Release the keys between captures. Each process accepts up to eight captures.
4. Read `stock-discovery.log` in the copied profile. Record the exact executable, official and extra PAKs, and UE4SS version alongside the log when comparing builds. Each process writes a fresh log.

## Reading the log

- `parity` lines report unique actor counts by membership mask. `1` means class-scoped census, `2` means main stock registry, and `4` means raid registry. Masks add together, so `3` means census and main registry. A source reports status, raw count, same-world matches and excluded entries. Only `complete` sources support absence claims for the sampled world.
- `actor` lines report a sample of those members, with differences listed first. `begin` lines are observed post-BeginPlay witnesses for gimmicks, spawners, enemies and supporters. Registry membership is measured at the snapshot, and the five-second window does not run another census.
- Rows use the actor's actual streamed level and include reflected IDs, class identity, owner or spawner and a loaded mesh when those fields are present. `probe_disposition` labels known families for investigation. It is independent of multiplayer publishing, interaction, reach and other production guards.
- The report has up to 128 detail rows per capture. Summary counts remain available when detail rows are omitted. Registry entries are read without mutating them, and any source exceeding the 8,192-index inspection limit is marked `truncated`.
