param(
    [Parameter(Mandatory)] [string] $Profile,
    [Parameter(Mandatory)] [ValidateSet('Desktop', 'Guest')] [string] $Client
)

$ErrorActionPreference = 'Stop'
$profilePath = (Resolve-Path -LiteralPath $Profile).ProviderPath
$configPath = Join-Path $profilePath 'Saved\Config\WindowsNoEditor'
$settingsPath = Join-Path $configPath 'GameUserSettings.ini'
New-Item -ItemType Directory -Path $configPath -Force | Out-Null

# Both copied profiles use the same engine FPS limit to share the GPU.
$section = '[/Script/Engine.GameUserSettings]'
$settings = if (Test-Path -LiteralPath $settingsPath) { [IO.File]::ReadAllText($settingsPath) } else { '' }
$sectionPattern = '(?ims)^\[/Script/Engine\.GameUserSettings\][ \t]*\r?\n(?<values>.*?)(?=^\[|\z)'
$sectionMatch = [regex]::Match($settings, $sectionPattern)
if ($sectionMatch.Success) {
    $values = $sectionMatch.Groups['values']
    $updated = [regex]::Replace($values.Value, '(?im)^[ \t]*FrameRateLimit[ \t]*=[^\r\n]*', 'FrameRateLimit=60.000000')
    if ($updated -notmatch '(?m)^FrameRateLimit=') {
        $updated = "FrameRateLimit=60.000000`r`n" + $updated
    }
    $settings = $settings.Remove($values.Index, $values.Length).Insert($values.Index, $updated)
} else {
    $settings += "`r`n$section`r`nVersion=5`r`nFrameRateLimit=60.000000`r`n"
}
[IO.File]::WriteAllText($settingsPath, $settings)

# Keep both 800x450 test windows visible where the primary work area has room.
Add-Type -AssemblyName System.Windows.Forms
$area = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
if ($area.Width -ge 1656 -and $area.Height -ge 520) {
    $x = if ($Client -eq 'Desktop') { $area.Left + 12 } else { $area.Right - 828 }
    "-WinX=$x"
    "-WinY=$($area.Top + 12)"
} elseif ($area.Width -ge 840 -and $area.Height -ge 1030) {
    $y = if ($Client -eq 'Desktop') { $area.Top + 12 } else { $area.Bottom - 512 }
    "-WinX=$($area.Left + 12)"
    "-WinY=$y"
}
