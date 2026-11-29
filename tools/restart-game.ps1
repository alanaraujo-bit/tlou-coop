param([switch]$NoCopy, [int]$WaitSec = 25)
# Rebuild output -> game folder, restart the game, wait for the mod's control server.
$G = "C:\Games\The Last of Us - Part I"
$repo = Split-Path $PSScriptRoot -Parent
Get-Process tlou-i -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 3
if (-not $NoCopy) {
    # The killed process can hold the ASI for a few seconds.
    for ($i = 0; $i -lt 20; $i++) { try { Copy-Item "$repo\out\bin\T1X.Coop\T1X.Coop.asi" $G -Force -ErrorAction Stop; break } catch { Start-Sleep 1 } }
}
Start-Process "$G\launcher.exe" -WorkingDirectory $G
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$t0 = Get-Date
do { Start-Sleep 2; $r = & $ctl ping -TimeoutMs 500 } until ($r -eq 'pong' -or ((Get-Date) - $t0).TotalSeconds -gt 90)
Start-Sleep $WaitSec
"game up: $r"

