param([switch]$Ellie, [string]$Toggle = 'b:150', [string]$Untoggle = 'b:150', [string]$Len = '6000', [int]$SettleMs = 900, [int]$Rounds = 2)
# Finds player-object fields that flip with an action (e.g. crouch): changed by Toggle, restored by Untoggle,
# and stable while idle. Repeats to drop coincidences.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'; $pad = Join-Path $PSScriptRoot 'pad.ps1'
function Ptr { if ($Ellie) { ((& $ctl ellie) -split 'addr=')[1].Split(' ')[0] } else { ((& $ctl pos) -split 'ptr=0x')[1] } }
function DiffSet([string]$action) {
    $p = Ptr
    & $ctl "snap 0 $p $Len" | Out-Null
    if ($action) { & $pad $action -GapMs 0 | Out-Null }
    Start-Sleep -Milliseconds $SettleMs
    if ((Ptr) -ne $p) { return $null }   # relocated mid-test
    $m = @{}
    foreach ($l in ((& $ctl "diff 0 400") -split "`n" | Select-Object -Skip 1)) {
        if ($l -match '^\+(\w+) (\w+)->(\w+)') { $m[$Matches[1]] = @($Matches[2], $Matches[3]) }
    }
    $m
}
$keep = $null
for ($r = 0; $r -lt $Rounds; $r++) {
    $noise = $null; while (-not $noise) { $noise = DiffSet '' }
    $on = $null; while (-not $on) { $on = DiffSet $Toggle }
    $off = $null; while (-not $off) { $off = DiffSet $Untoggle }
    $cand = @{}
    foreach ($k in $on.Keys) {
        if ($noise.ContainsKey($k) -or -not $off.ContainsKey($k)) { continue }
        if ($off[$k][1] -eq $on[$k][0] -and $off[$k][0] -eq $on[$k][1]) { $cand[$k] = $on[$k] }
    }
    if ($null -eq $keep) { $keep = $cand } else { foreach ($k in @($keep.Keys)) { if (-not $cand.ContainsKey($k)) { $keep.Remove($k) } } }
    "round ${r}: noise=$($noise.Count) on=$($on.Count) off=$($off.Count) candidates=$($keep.Count)"
}
$keep.Keys | Sort-Object { [Convert]::ToInt32($_, 16) } | ForEach-Object { "+$_  idle=$($keep[$_][0])  active=$($keep[$_][1])" }

