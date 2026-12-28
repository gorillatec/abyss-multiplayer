# Player emotes

This pack adds eight original gestures and the two states of a 45-degree menu slice. The game supplies the skeleton, mesh, outfits and materials. The PAK contains only the new animation sequences and wheel textures.

## Build the pack

Use PowerShell 7, Python 3 with NumPy, Unreal Engine 4.25.4 with its C++ editor toolchain and .NET Framework SDK, and a compatible copy of the Made in Abyss Modding Kit. The kit needs `Content/MadeInAbyss/Characters/SKEL_Human.uasset` and `Documentation/RecoveredProperties/Properties.sqlite`.

From the repository root, set `$Engine` to the Unreal installation's `Engine` directory, `$Sdk` to the kit root, and `$Build` to a new, short staging path outside the game and SDK.

```powershell
./extras/emotes/Build.ps1 -Engine $Engine -Sdk $Sdk -Root $Build
```

The script builds an isolated editor module, creates the sequences, reopens them in a separate editor process and checks the tracks against the source poses. It then cooks for Windows and verifies the PAK mount, file list and contents. A cold shader cache can slow down the first cook. The final file is `AbyssMultiplayerEmotes_P.pak` under the staging directory. Keep the PAK with its matching mod version. Do not distribute the staging project or SDK files.

## Motion design

`motions.py` samples gestures at 24 frames per second. Joint rotations and a planted-foot solve produce the motion in place. The root stays fixed, and none of the clips trigger game events. Clip names match the wheel in clockwise order. `Wheel.h` draws a normal and a selected slice during the editor build. The game rotates each slice around its lower midpoint and draws the captions separately.

| Gesture | Seconds | Motion |
| --- | ---: | --- |
| Wave | 2.25 | Raised hand with a delayed wrist sweep |
| Yes | 1.50 | Double nod with a knee dip |
| Dance | 4.00 | Alternating disco points and side steps |
| Cheer | 2.125 | Windup and double fist pump |
| No | 1.75 | Side-to-side head shake |
| Laugh | 2.25 | Hand to face and bouncing shoulders |
| Bow | 2.125 | Forward bend with a held pause |
| Shrug | 2.00 | Lifted shoulders and open palms |

When changing a gesture, inspect the skinned front and side views on both body types, including the entry and exit blends. Check each frame for hand, face, sleeve and backpack intersections. Verify movement cancels the gesture and that no attack, sound, damage or equipment events fire.
