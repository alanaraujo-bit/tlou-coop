param([switch]$NoCopy, [int]$WaitSec = 25)
# Rebuild output -> game folder, restart the game, wait for the mod's control server.
# Game folder: $env:TLOU_DIR, or the folder that contains this repo.
$G = if ($env:TLOU_DIR) { $env:TLOU_DIR } else { Split-Path (Split-Path $PSScriptRoot -Parent) -Parent }
$repo = Split-Path $PSScriptRoot -Parent
# The crash reporter keeps the game files busy; closing it declines the report.
Get-Process tlou-i, crs-handler, crs-uploader, crs-video -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 3
if (-not $NoCopy) {
    # The killed process can hold the ASI for a few seconds.
    $copied = $false
    for ($i = 0; $i -lt 20 -and -not $copied; $i++) { try { Copy-Item "$repo\out\bin\T1X.Coop\T1X.Coop.asi" $G -Force -ErrorAction Stop; $copied = $true } catch { Start-Sleep 1 } }
    if (-not $copied) { throw "could not copy T1X.Coop.asi into the game folder" }
}
try { Start-Process "$G\launcher.exe" -WorkingDirectory $G -ErrorAction Stop } catch { throw "game launch failed (UAC prompt declined?): $($_.Exception.Message)" }
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$t0 = Get-Date
$dismiss = Join-Path $PSScriptRoot 'dismiss-dialogs.ps1'   # "safe mode?" prompt after a crash blocks startup
do { Start-Sleep 2; & $dismiss | Out-Null; $r = & $ctl ping -TimeoutMs 500 } until ($r -eq 'pong' -or ((Get-Date) - $t0).TotalSeconds -gt 90)
for ($i = 0; $i -lt $WaitSec; $i += 2) { Start-Sleep 2; & $dismiss | Out-Null }
"game up: $r"



