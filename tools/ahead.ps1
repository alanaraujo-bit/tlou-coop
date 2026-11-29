param([double]$Dist = 4, [double]$Side = 0)
# Prints the point $Dist metres in front of the player (yaw from the locator quaternion at +0x1c0).
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$pos = (& $ctl pos) -split ' '
$x = [double]$pos[1]; $y = [double]$pos[2]; $z = [double]$pos[3]
$ptr = [Convert]::ToUInt64(($pos[4] -split '0x')[1], 16)
$q = (& $ctl ("readf {0:x} 4" -f ($ptr + 0x1c0))) -split "`n" | ForEach-Object { [double](($_ -split ':')[1]) }
$yaw = 2 * [math]::Atan2($q[1], $q[3])
[string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:F2},{1:F2},{2:F2}", ($x + [math]::Sin($yaw) * $Dist + [math]::Cos($yaw) * $Side), $y, ($z + [math]::Cos($yaw) * $Dist - [math]::Sin($yaw) * $Side))


