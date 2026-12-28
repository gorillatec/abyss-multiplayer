# Work in a fresh project. Only the compatible rig is copied from the SDK.
param(
    [Parameter(Mandatory)][string]$Engine,
    [Parameter(Mandatory)][string]$Sdk,
    [Parameter(Mandatory)][string]$Root
)
$ErrorActionPreference = 'Stop'
$Engine = (Resolve-Path -LiteralPath $Engine).Path
$Sdk = (Resolve-Path -LiteralPath $Sdk).Path
$Root = [IO.Path]::GetFullPath($Root)
if (Test-Path -LiteralPath $Root) { throw 'Choose a new staging folder.' }
$version = Get-Content (Join-Path $Engine 'Build/Build.version') -Raw | ConvertFrom-Json
if ("$($version.MajorVersion).$($version.MinorVersion).$($version.PatchVersion)" -ne '4.25.4') {
    throw 'Use Unreal Engine 4.25.4.'
}
$stage = Join-Path $Root 'Stage'
$project = Join-Path $stage 'MotionTools.uproject'
$folder = 'MadeInAbyss/Characters/SKEL_Human.uasset'
$skeleton = Join-Path $Sdk "Content/$folder"
$copy = Join-Path $stage "Content/$folder"
$before = (Get-FileHash -LiteralPath $skeleton).Hash
New-Item -ItemType Directory -Path (Split-Path $copy), "$stage/Config" | Out-Null
Copy-Item -LiteralPath $skeleton -Destination $copy
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Source') -Destination "$stage/Source" -Recurse
@{
    FileVersion = 3
    EngineAssociation = '4.25'
    Modules = @(@{ Name = 'MotionTools'; Type = 'Editor'; LoadingPhase = 'Default' })
    Plugins = @(
        @{ Name = 'PythonScriptPlugin'; Enabled = $true }
        @{ Name = 'EditorScriptingUtilities'; Enabled = $true }
        @{ Name = 'OculusVR'; Enabled = $false }
        @{ Name = 'SteamVR'; Enabled = $false }
    )
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $project -Encoding utf8
@"
[/Script/UnrealEd.ProjectPackagingSettings]
BlueprintNativizationMethod=Disabled
bShareMaterialShaderCode=False
bSharedMaterialNativeLibraries=False
bCookAll=False
bGenerateChunks=False
"@ | Set-Content -LiteralPath "$stage/Config/DefaultGame.ini" -Encoding utf8
$unused = [Math]::Max(0, [Environment]::ProcessorCount - 4)
@"
[DevOptions.Shaders]
NumUnusedShaderCompilingThreads=$unused
NumUnusedShaderCompilingThreadsDuringGame=$unused
"@ | Set-Content -LiteralPath "$stage/Config/DefaultEngine.ini" -Encoding utf8

& python -B (Join-Path $PSScriptRoot 'motions.py') $Sdk "$Root/tracks"
if ($LASTEXITCODE) { throw 'Motion generation failed.' }
& "$Engine/Binaries/DotNET/UnrealBuildTool.exe" MotionToolsEditor Win64 Development "-Project=$project" -WaitMutex -NoHotReloadFromIDE -MaxParallelActions=2 -NoXGE
if ($LASTEXITCODE) { throw 'Editor module build failed.' }

function Invoke-MotionStage([string]$Name, [string[]]$Options) {
    $log = Join-Path $Root "$Name.log"
    $parameters = @('"{0}"' -f $project) + @('-unattended','-nosound','-nop4','-NoSplash',
                    '-nullrhi','-NoSteam','-DDC=NoShared', "-abslog=""$log""") + $Options
    $process = Start-Process -FilePath "$Engine/Binaries/Win64/UE4Editor-Cmd.exe" -WorkingDirectory $Root -ArgumentList $parameters -WindowStyle Hidden -PassThru
    $process.WaitForExit()
    if ($process.ExitCode) { throw "Editor $Name failed. See $log" }
}
Invoke-MotionStage Author @('-run=Motion', '-Mode=Author')
Invoke-MotionStage Verify @('-run=Motion', '-Mode=Verify')
$dir = Join-Path $stage 'Content/AbyssMultiplayer/Emotes'
$clips = (Get-ChildItem -LiteralPath $dir -Filter '*.uasset' | ForEach-Object { '/Game/AbyssMultiplayer/Emotes/' + $_.BaseName }) -join '+'
Invoke-MotionStage Cook @('-run=Cook', '-TargetPlatform=WindowsNoEditor', "-CookDir=""$dir""", '-CookSinglePackage', "-Map=$clips", '-NoDefaultMaps', '-NoGameAlwaysCook', '-SkipSoftReferences')
if ((Get-FileHash -LiteralPath $skeleton).Hash -ne $before -or (Get-FileHash -LiteralPath $copy).Hash -ne $before) {
    throw 'The staging skeleton no longer matches the original SDK input.'
}
& (Join-Path $PSScriptRoot 'Pack.ps1') -Engine $Engine -Root $Root
