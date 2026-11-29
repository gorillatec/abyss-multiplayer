[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Kit,
    [Parameter(Mandatory)] [string] $Archive,
    [Parameter(Mandatory)] [string] $RunsRoot,
    [Parameter(Mandatory)] [string] $GameInstall,
    [Parameter(Mandatory)] [string] $GuestBin,
    [Parameter(Mandatory)] [string] $CoordinationLock,
    [Parameter(Mandatory)] [ValidatePattern('^\d+\.\d+\.\d+$')] [string] $Version,
    [string] $UE4SS4Runtime,
    [switch] $CheckOnly
)

$ErrorActionPreference = 'Stop'
$gameName = 'MadeInAbyss-Win64-Shipping.exe'
$mainDll = 'AbyssMultiplayer\dlls\main.dll'
$probeDll = 'AbyssTestFramePacing\dlls\main.dll'
$modLog = 'AbyssMultiplayer\multiplayer.log'
$probeLog = 'AbyssTestFramePacing\frame-pacing.log'

# Resolves a directory before it can become a move or cleanup boundary.
function Get-TestDirectory([string] $Path) {
    $directory = Get-Item -LiteralPath $Path
    if (!$directory.PSIsContainer -or ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected a regular test directory: $Path"
    }
    return $directory.FullName.TrimEnd('\')
}

# Hashes local files and ZIP entries with the same Windows PowerShell implementation.
function Get-StreamHash([IO.Stream] $Stream) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Stream)).Replace('-', '') }
    finally { $sha.Dispose(); $Stream.Dispose() }
}
function Get-FileDigest([string] $Path) { return Get-StreamHash ([IO.File]::OpenRead($Path)) }

# Recognizes only the normal game executable and an explicit copied test profile.
function Get-TestProfile($Game) {
    if ($Game.ExecutablePath -notin @($shipping, $bootstrap) -or $Game.CommandLine -notmatch '(?i)(?:^|\s)"?-SaveToUserDir"?(?=\s|$)' -or
        $Game.CommandLine -notmatch '(?i)(?:^|\s)"?-AbyssTestFramePacing"?(?=\s|$)') { return }
    $argument = [regex]::Match($Game.CommandLine, '(?i)(?:^|\s)(?:"-UserDir=([^"]+)"|-UserDir="([^"]+)"|-UserDir=([^\s"]+))(?=\s|$)')
    if (!$argument.Success) { return }
    $profile = ($argument.Groups | Select-Object -Skip 1 | Where-Object Success | Select-Object -First 1).Value
    $profile = [IO.Path]::GetFullPath($profile.Replace('/', '\')).TrimEnd('\')
    if (!$profile.StartsWith($runsPrefix, [StringComparison]::OrdinalIgnoreCase)) { return }
    $relative = $profile.Substring($runsPrefix.Length)
    if ($relative -notmatch '^(steam-desktop\\run-[0-9a-f]{32}\\Profile|sandboxie-pair-[^\\]+\\GuestProfile|paired-live-[^\\]+\\(GuestProfile|Desktop\\run-[0-9a-f]{32}\\Profile))$') { return }
    if (Test-Path -LiteralPath (Join-Path $profile 'Saved\SaveGames\Slot00.sav') -PathType Leaf) { return $profile }
}
function Get-Games { Get-CimInstance Win32_Process -Filter "Name='$gameName'" }
function Get-AllGames { Get-CimInstance Win32_Process -Filter "Name='$gameName' OR Name='MadeInAbyss.exe'" }

# Rechecks process creation and launch flags before stopping a previously identified test.
function Stop-CopiedGame($Game) {
    $current = Get-CimInstance Win32_Process -Filter "ProcessId=$($Game.ProcessId)"
    if (!$current) { return }
    if ($current.CreationDate -ne $Game.CreationDate -or $current.CommandLine -cne $Game.CommandLine -or
        $current.ExecutablePath -ne $shipping -or !(Get-TestProfile $current)) { throw 'The test process identity changed.' }
    $process = Get-Process -Id $Game.ProcessId -ErrorAction SilentlyContinue
    if ($process) {
        if ($process.CloseMainWindow() -and $process.WaitForExit(2500)) { return }
        try {
            if (!$process.HasExited) { $process.Kill() }
        } catch {
            if (!$process.HasExited) { throw }
        }
        if (!$process.WaitForExit(5000)) { throw "Test game did not exit: $($Game.ProcessId)" }
    }
}
function Wait-TestCondition([string] $Description, [int] $Seconds, [scriptblock] $Condition) {
    $deadline = [datetime]::UtcNow.AddSeconds($Seconds)
    do {
        if (& $Condition) { return }
        Start-Sleep -Milliseconds 500
    } while ([datetime]::UtcNow -lt $deadline)
    throw "Timed out waiting for $Description."
}

# Validates the release, copied Lily inputs, and ownership before touching either game.
$Kit = Get-TestDirectory $Kit
$RunsRoot = Get-TestDirectory $RunsRoot
$GameInstall = Get-TestDirectory $GameInstall
$GuestBin = Get-TestDirectory $GuestBin
$CoordinationLock = [IO.Path]::GetFullPath($CoordinationLock)
$null = Get-TestDirectory (Split-Path -Parent $CoordinationLock)
$runsPrefix = $RunsRoot + '\'
$hostBin = Get-TestDirectory (Join-Path $GameInstall 'MadeInAbyss-BSFD\Binaries\Win64')
$shipping = Join-Path $hostBin $gameName
$bootstrap = Join-Path $GameInstall 'MadeInAbyss.exe'
$guestMods = Join-Path $GuestBin 'Mods'
$kitMods = Get-TestDirectory (Join-Path $Kit 'Mods')
if ($GuestBin -eq $hostBin -or (Split-Path -Leaf $GuestBin) -ne 'Win64') { throw 'Expected a separate guest Win64 directory.' }
if (Test-Path -LiteralPath $guestMods) { $null = Get-TestDirectory $guestMods }
$loaderUpgrade = @()
if ($UE4SS4Runtime) {
    $UE4SS4Runtime = Get-TestDirectory $UE4SS4Runtime
    $enginePath = Get-TestDirectory (Join-Path $UE4SS4Runtime 'ue4ss')
    # Preserve the current flat loader layout. The official 4.0.0 proxy supports it.
    $loaderFiles = @(
        @{ Name='dwmapi.dll'; Source=(Join-Path $UE4SS4Runtime 'dwmapi.dll');
           Digest='21FAFB3E49958E2B16721D57D5C1AF3EFCAAAE6D91A430BB6124A67E80F5FB42' },
        @{ Name='UE4SS.dll'; Source=(Join-Path $enginePath 'UE4SS.dll');
           Digest='3843D81A8280096B0DE3C750EEBF15507E374C250DC551CBF07E7BE7ACC1E2BA' }
    )
    foreach ($file in $loaderFiles) {
        if ((Get-FileDigest $file.Source) -ne $file.Digest) { throw "Unexpected 4.0.0 loader file: $($file.Name)" }
        foreach ($folder in @($hostBin, $GuestBin)) {
            if (Test-Path -LiteralPath (Join-Path $folder 'ue4ss/UE4SS.dll')) {
                throw "A separate UE4SS layout already exists in $folder"
            }
            $destination = Join-Path $folder $file.Name
            if ($folder -eq $GuestBin -and !(Test-Path -LiteralPath $destination)) { continue }
            $original = Get-Item -LiteralPath $destination
            if ($original.PSIsContainer -or ($original.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Unexpected loader destination: $destination"
            }
            if ((Get-FileDigest $destination) -ne $file.Digest) {
                $loaderUpgrade += [pscustomobject]@{ Source=$file.Source; Digest=$file.Digest; Destination=$destination;
                    BackupName="$(if ($folder -eq $hostBin) { 'desktop' } else { 'guest' })-$($file.Name)" }
            }
        }
    }
}
$steam = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam').SteamPath
foreach ($file in @($shipping, $bootstrap, (Join-Path $steam 'steam.exe'), (Join-Path $hostBin 'UE4SS-settings.ini'),
    (Join-Path $Kit 'Start-Live-Test.ps1'), (Join-Path $Kit 'Start-Sandboxie-Guest.ps1'),
    (Join-Path $Kit 'Prepare-DualClientProfile.ps1'), (Join-Path $Kit 'SaveGames\Slot00.sav'),
    (Join-Path $Kit 'SaveGames\Slot04.sav'), (Join-Path $Kit 'SaveGames\System.sav'),
    (Join-Path $kitMods 'AbyssTestFramePacing\enabled.txt'),
    (Join-Path $kitMods $probeDll))) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required input is missing: $file" }
}
$kitDirectories = @(Get-ChildItem -LiteralPath $kitMods -Directory -Force | Select-Object -ExpandProperty Name)
if (Compare-Object @('AbyssMultiplayer', 'AbyssTestFramePacing') $kitDirectories) {
    throw 'The kit must contain only AbyssMultiplayer and its frame probe.'
}
$guestPaks = Join-Path (Split-Path -Parent (Split-Path -Parent $GuestBin)) 'Content\Paks'
if ((Test-Path -LiteralPath $guestPaks) -and (Get-ChildItem -LiteralPath $guestPaks -File -Recurse -Filter '*.pak' |
    Where-Object Name -notin @('MadeInAbyss-BSFD-WindowsNoEditor.pak', 'MadeInAbyss-BSFD-WindowsNoEditor_0_P.pak'))) {
    throw 'An extra PAK exists in the guest copy. Its packages must be isolated before running this test.'
}
$archivePath = (Resolve-Path -LiteralPath $Archive).ProviderPath
if ((Split-Path -Leaf $archivePath) -ne "AbyssMultiplayer-v$Version.zip") { throw 'The archive name does not match Version.' }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($archivePath)
$fileHashes = @{}
try {
    foreach ($relative in @($mainDll, 'AbyssMultiplayer\dlls\steam_api64.dll', 'AbyssMultiplayer\enabled.txt')) {
        $entryPath = 'Mods/' + $relative.Replace('\', '/')
        $entries = @($zip.Entries | Where-Object { $_.FullName.Replace('\', '/') -ceq $entryPath })
        $fileHashes[$relative] = Get-FileDigest (Join-Path $kitMods $relative)
        if ($entries.Count -ne 1 -or (Get-StreamHash ($entries[0].Open())) -ne $fileHashes[$relative]) {
            throw "The kit does not match the release archive: $relative"
        }
    }
} finally { $zip.Dispose() }
$fileHashes[$probeDll] = Get-FileDigest (Join-Path $kitMods $probeDll)

$existingLock = if (Test-Path -LiteralPath $CoordinationLock) { Get-Content -LiteralPath $CoordinationLock -Raw | ConvertFrom-Json }
if ((Test-Path -LiteralPath $CoordinationLock) -and ($existingLock.owner -cne 'AbyssMultiplayer' -or
    $existingLock.nonce -notmatch '^[0-9a-f]{32}$' -or $existingLock.acquirer_pid -le 0)) {
    throw 'The active game-test lock does not belong to AbyssMultiplayer.'
}
$allGames = @(Get-AllGames)
$oldGames = @($allGames | Where-Object Name -eq $gameName)
if ($oldGames.Count -gt 2 -or ($allGames.Count -and !$existingLock)) { throw 'The running games are outside an owned test pair.' }
foreach ($game in $allGames) {
    if (!(Get-TestProfile $game)) { throw "Game $($game.ProcessId) is outside the approved copied test scope." }
    if ($game.Name -ne $gameName -and $game.ProcessId -notin $oldGames.ParentProcessId) {
        throw "Bootstrap $($game.ProcessId) has no qualified test game."
    }
}
if ($CheckOnly) {
    Write-Output "PREFLIGHT OK: v$Version archive and kit match. Qualified running test games: $($oldGames.Count)."
    return
}
if ($existingLock -and !$oldGames.Count) { throw 'A previous test coordinator is still starting or restoring the game.' }
foreach ($game in $oldGames) { Stop-CopiedGame $game }
Wait-TestCondition 'the previous test coordinator to restore the game and release its lock' 30 {
    !(Test-Path -LiteralPath $CoordinationLock) -and !(Get-AllGames)
}

# Claims the shared lock before staging new files. Only this nonce can release it.
$nonce = [guid]::NewGuid().ToString('N')
$record = @{ owner = 'AbyssMultiplayer'; nonce = $nonce; acquirer_pid = $PID
             started_utc = [datetime]::UtcNow.ToString('o'); purpose = "Paired live test v$Version" }
$lockStream = [IO.File]::Open($CoordinationLock, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
try {
    $lockBytes = [Text.Encoding]::UTF8.GetBytes(($record | ConvertTo-Json -Compress))
    $lockStream.Write($lockBytes, 0, $lockBytes.Length)
} finally { $lockStream.Dispose() }

$run = Join-Path $RunsRoot "paired-live-v$Version-$nonce"
$desktopRuns = Join-Path $run 'Desktop'
$guestProfile = Join-Path $run 'GuestProfile'
$guestSaves = Join-Path $guestProfile 'Saved\SaveGames'
$stage = Join-Path $GuestBin "AbyssStagedMods-$nonce"
$backup = Join-Path $GuestBin "AbyssOriginalMods-$nonce"
$desktopOut = Join-Path $run 'desktop-out.log'
$desktopError = Join-Path $run 'desktop-error.log'
$guestInstalled = $false
$updatedLoader = @()
$pairReady = $false
$launcher = $null

# Moves isolated guest directories only within the resolved GuestBin.
function Move-GuestMods([string] $Source, [string] $Destination) {
    if ((Split-Path -Parent (Get-TestDirectory $Source)) -ne $GuestBin -or
        (Split-Path -Parent $Destination) -ne $GuestBin -or (Test-Path -LiteralPath $Destination)) {
        throw 'The guest mod directory move is outside the expected staging layout.'
    }
    [IO.Directory]::Move($Source, $Destination)
}
function Get-PairGames {
    foreach ($game in Get-Games) {
        $profile = Get-TestProfile $game
        if ($profile -and $profile.StartsWith($run + '\', [StringComparison]::OrdinalIgnoreCase)) { $game }
    }
}
function Test-ReadyLog([string] $Path, [string] $Pattern) {
    return (Test-Path -LiteralPath $Path -PathType Leaf) -and
           ([bool](Select-String -LiteralPath $Path -Pattern $Pattern -Quiet -ErrorAction SilentlyContinue))
}

try {
    New-Item -ItemType Directory -Force -Path $desktopRuns, $guestSaves | Out-Null
    foreach ($file in $loaderUpgrade) {
        $original = Join-Path $run $file.BackupName
        [IO.File]::Copy($file.Destination, $original, $false)
        if ((Get-FileDigest $original) -ne (Get-FileDigest $file.Destination)) { throw "Loader backup failed: $original" }
        $updatedLoader += [pscustomobject]@{ Destination=$file.Destination; Backup=$original }
        [IO.File]::Copy($file.Source, $file.Destination, $true)
        if ((Get-FileDigest $file.Destination) -ne $file.Digest) { throw "Loader install failed: $($file.Destination)" }
    }
    foreach ($name in @('Slot00.sav', 'Slot04.sav', 'System.sav')) {
        $source = Join-Path $Kit "SaveGames\$name"
        $destination = Join-Path $guestSaves $name
        Copy-Item -LiteralPath $source -Destination $destination
        if ((Get-FileDigest $source) -ne (Get-FileDigest $destination)) { throw "Copied save failed verification: $name" }
    }
    Copy-Item -LiteralPath $kitMods -Destination $stage -Recurse
    Set-Content -LiteralPath (Join-Path $stage 'mods.txt') -Value '' -Encoding ascii
    foreach ($relative in $fileHashes.Keys) {
        if ((Get-FileDigest (Join-Path $stage $relative)) -ne $fileHashes[$relative]) {
            throw "Guest staging failed verification: $relative"
        }
    }
    if (Test-Path -LiteralPath $guestMods) { Move-GuestMods $guestMods $backup }
    Move-GuestMods $stage $guestMods
    $guestInstalled = $true

    $settings = @{ ABYSS_LIVE_GAME = $GameInstall; ABYSS_LIVE_KIT = $Kit; ABYSS_LIVE_RUNS = $desktopRuns
                   ABYSS_LIVE_LOW_RES = '1'; ABYSS_LIVE_IN_PLACE = '0'; ABYSS_LIVE_UPDATE = '0'; ABYSS_LIVE_FPS_BASELINE = '0' }
    $previous = @{}
    try {
        foreach ($key in $settings.Keys) {
            $previous[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
            [Environment]::SetEnvironmentVariable($key, $settings[$key], 'Process')
        }
        $shell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        $hostScript = Join-Path $Kit 'Start-Live-Test.ps1'
        $launcher = Start-Process -FilePath $shell -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"{0}"' -f $hostScript)) `
            -WindowStyle Hidden -RedirectStandardOutput $desktopOut -RedirectStandardError $desktopError -PassThru
    } finally {
        foreach ($key in $previous.Keys) { [Environment]::SetEnvironmentVariable($key, $previous[$key], 'Process') }
    }
    Wait-TestCondition "desktop Steam initialization ($desktopOut)" 75 {
        if ($launcher.HasExited) { throw "Desktop launcher exited. Check $desktopError" }
        (Test-ReadyLog $desktopOut '^READY: copied Slot00') -and @(Get-PairGames).Count -eq 1
    }
    if ((Get-FileDigest (Join-Path (Join-Path $hostBin 'Mods') $mainDll)) -ne $fileHashes[$mainDll]) {
        throw 'The running desktop test does not match the release archive.'
    }
    $guestLauncher = Join-Path $Kit 'Start-Sandboxie-Guest.ps1'
    $guestLaunch = @{ Seen = $false; Retried = $false; RetryAt = [datetime]::UtcNow.AddSeconds(15) }
    & $guestLauncher -Profile $guestProfile
    Wait-TestCondition 'both copied Steam sessions and frame probes' 90 {
        # Boxed Steam can drop the first request while clearing the previous game.
        if (@(Get-AllGames | Where-Object { (Get-TestProfile $_) -eq $guestProfile }).Count) {
            $guestLaunch.Seen = $true
        }
        if (!$guestLaunch.Seen -and !$guestLaunch.Retried -and [datetime]::UtcNow -ge $guestLaunch.RetryAt) {
            $guestLaunch.Retried = $true
            & $guestLauncher -Profile $guestProfile | Out-Null
        }
        $active = @(Get-PairGames | ForEach-Object { Get-TestProfile $_ })
        $active.Count -eq 2 -and $guestProfile -in $active -and
        (Test-ReadyLog (Join-Path $guestMods $modLog) 'Steam transport ready') -and
        (Test-ReadyLog (Join-Path $hostBin "Mods\$probeLog") '^Test frame pacing hook ready') -and
        (Test-ReadyLog (Join-Path $guestMods $probeLog) '^Test frame pacing hook ready')
    }
    $pairReady = $true
    Write-Output "BOTH READY: v$Version with copied Lily profiles. Test run: $run"
    while (Get-PairGames) { Start-Sleep -Seconds 1 }
} finally {
    foreach ($game in Get-PairGames) { Stop-CopiedGame $game }
    if ($launcher -and !$launcher.WaitForExit(30000)) { throw "Desktop cleanup did not finish. Lock retained: $CoordinationLock" }
    if ($launcher -and (Get-ChildItem -LiteralPath $desktopRuns -Directory -Filter 'run-*' |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'OriginalMods') })) {
        throw "Desktop mod backup still needs restoration. Lock retained: $CoordinationLock"
    }
    if ($guestInstalled) {
        foreach ($relative in @($modLog, $probeLog)) {
            $path = Join-Path $guestMods $relative
            if (Test-Path -LiteralPath $path -PathType Leaf) { Copy-Item -LiteralPath $path -Destination (Join-Path $run ('guest-' + (Split-Path -Leaf $path))) }
        }
        if ((Get-FileDigest (Join-Path $guestMods $mainDll)) -ne $fileHashes[$mainDll]) {
            throw "The guest mod changed during the run. Backup retained: $backup"
        }
        Move-GuestMods $guestMods $stage
    }
    if (Test-Path -LiteralPath $backup) { Move-GuestMods $backup $guestMods }
    if (Test-Path -LiteralPath $stage) {
        if ((Split-Path -Parent (Get-TestDirectory $stage)) -ne $GuestBin) { throw 'Guest stage escaped its test directory.' }
        Remove-Item -LiteralPath $stage -Recurse
    }
    if (!$pairReady) {
        foreach ($file in $updatedLoader) { [IO.File]::Copy($file.Backup, $file.Destination, $true) }
    }
    $lock = Get-Content -LiteralPath $CoordinationLock -Raw | ConvertFrom-Json
    if ($lock.owner -ceq 'AbyssMultiplayer' -and $lock.nonce -ceq $nonce) { Remove-Item -LiteralPath $CoordinationLock }
}
