param([Parameter(Mandatory)][string]$Engine, [Parameter(Mandatory)][string]$Root)
$ErrorActionPreference = 'Stop'
$tool = Join-Path $Engine 'Binaries/Win64/UnrealPak.exe'
$mount = '../../../MadeInAbyss-BSFD/Content/AbyssMultiplayer/Emotes/'
$cooked = Join-Path $Root 'Stage/Saved/Cooked/WindowsNoEditor/MotionTools/Content/AbyssMultiplayer/Emotes'
$pak = Join-Path $Root 'AbyssMultiplayerEmotes_P.pak'
$files = foreach ($clip in 'Wave','Yes','Dance','Cheer','No','Laugh','Bow','Shrug') {
    foreach ($extension in 'uasset','uexp') { "A_$clip.$extension" }
}
$files += 'T_EmoteFocus.uasset','T_EmoteFocus.uexp','T_EmoteSlice.uasset','T_EmoteSlice.uexp'
$response = Join-Path $Root 'emotes.txt'
$files | ForEach-Object {
    $path = (Resolve-Path -LiteralPath (Join-Path $cooked $_)).Path
    '"{0}" "{1}{2}"' -f $path, $mount, $_
} | Set-Content -LiteralPath $response -Encoding utf8
& $tool $pak "-Create=$response" | Out-Null
if ($LASTEXITCODE) { throw "UnrealPak create failed" }
$list = & $tool $pak -List
if ($LASTEXITCODE -or !($list -match [regex]::Escape($mount.TrimEnd('/')))) { throw 'Wrong package mount' }
$rows = $list | Select-String '^LogPakFile: Display: "([^"]+)" offset:.*sha1: ([0-9a-f]{40})'
if (Compare-Object $files @($rows | ForEach-Object { $_.Matches[0].Groups[1].Value }) -CaseSensitive) {
    throw 'Unexpected emote files'
}
foreach ($row in $rows) {
    $groups = $row.Matches[0].Groups
    $item = Join-Path $cooked $groups[1].Value
    if ((Get-FileHash -LiteralPath $item -Algorithm SHA1).Hash -ne $groups[2].Value) {
        throw "UnrealPak integrity failure for $item"
    }
}
& $tool $pak -Test | Out-Null
if ($LASTEXITCODE) { throw 'UnrealPak verification failed' }
Get-FileHash -LiteralPath $pak
