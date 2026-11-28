param(
    [Parameter(Mandatory)] [string] $Profile,
    [Parameter(Mandatory)] [ValidateSet('Desktop', 'Guest')] [string] $Client
)

$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath (Join-Path $Profile 'Saved\SaveGames') -PathType Container)) {
    throw 'The copied test profile is missing its SaveGames folder.'
}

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
