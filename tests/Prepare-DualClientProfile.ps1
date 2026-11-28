param(
    [Parameter(Mandatory)] [string] $Profile,
    [Parameter(Mandatory)] [ValidateSet('Desktop', 'Guest')] [string] $Client
)

$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath (Join-Path $Profile 'Saved\SaveGames') -PathType Container)) {
    throw 'The copied test profile is missing its SaveGames folder.'
}

# Keep both test clients audible when Windows focus switches between them.
$config = Join-Path $Profile 'Saved\Config\WindowsNoEditor'
$engineIni = Join-Path $config 'Engine.ini'
$settings = if (Test-Path -LiteralPath $engineIni -PathType Leaf) { [IO.File]::ReadAllText($engineIni) } else { '' }
$audioSection = [regex]'(?ims)^[ \t]*\[Audio\][ \t]*(?:\r?\n|\z)(?<body>.*?)(?=^[ \t]*\[|\z)'
$volume = 'UnfocusedVolumeMultiplier=1.0'
$newline = [Environment]::NewLine
if ($audioSection.IsMatch($settings)) {
    $settings = $audioSection.Replace($settings, {
        param($section)
        $body = $section.Groups['body'].Value -replace '(?im)^[ \t]*UnfocusedVolumeMultiplier[ \t]*=[^\r\n]*(?:\r?\n|\z)', ''
        "[Audio]$newline$volume$newline$body"
    })
} else {
    if ($settings -and !$settings.EndsWith([string][char]10)) {
        $settings += $newline
    }
    $settings += "[Audio]$newline$volume$newline"
}
New-Item -ItemType Directory -Path $config -Force | Out-Null
[IO.File]::WriteAllText($engineIni, $settings, [Text.UTF8Encoding]::new($true))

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
