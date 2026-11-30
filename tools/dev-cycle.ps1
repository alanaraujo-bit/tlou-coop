param([int]$Chapter = 3, [int]$Task = 8, [int]$LoadSec = 40, [switch]$NoCopy)
# Full dev loop: copy the fresh ASI, restart the game, load chapter/task, wait for the level, find the companion.
# Retries the menu navigation once when the first attempt does not reach a level (the first press is sometimes lost).
$t = $PSScriptRoot
& "$t\restart-game.ps1" -WaitSec 28 -NoCopy:$NoCopy   # the title screen ignores presses for a while after start
for ($try = 0; $try -lt 2; $try++) {
    & "$t\coopctl.ps1" 'devflags 3f2f 1' | Out-Null   # the dev menu needs it
    if ($try -gt 0) { & "$t\pad.ps1" -Steps b:100, b:100, b:100 -GapMs 400 | Out-Null }
    & "$t\play-task.ps1" -Chapter $Chapter -Task $Task | Out-Null
    & "$t\pad.ps1" a:100 | Out-Null
    $t0 = Get-Date
    do { Start-Sleep 3; $p = & "$t\coopctl.ps1" pos } until ($p -match '^pos [-0-9]' -or ((Get-Date) - $t0).TotalSeconds -gt $LoadSec)
    if ($p -match '^pos [-0-9]') { break }
}
Start-Sleep 5   # let the level settle
& "$t\coopctl.ps1" pos
& "$t\coopctl.ps1" 'ellie find' -TimeoutMs 20000
