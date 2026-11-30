param([int]$Chapter = 3, [int]$Task = 8, [int]$LoadSec = 40, [switch]$NoCopy)
# Full dev loop: copy the fresh ASI, restart the game, load chapter/task, wait for the level, find the companion.
$t = $PSScriptRoot
& "$t\restart-game.ps1" -WaitSec 20 -NoCopy:$NoCopy
& "$t\play-task.ps1" -Chapter $Chapter -Task $Task | Out-Null
& "$t\pad.ps1" a:100 | Out-Null
Start-Sleep $LoadSec
& "$t\coopctl.ps1" pos
& "$t\coopctl.ps1" 'ellie find' -TimeoutMs 20000
