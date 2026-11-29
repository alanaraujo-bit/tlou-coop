param([double]$Radius = 15, [int]$Entries = 120)
# Ranks nearby objects by how many vtable slots they share with the player's vtable (same base class).
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
function ReadQ([UInt64]$a, [int]$n) {
    (& $ctl ("readq {0:x} {1}" -f $a, $n)) -split "`n" | Where-Object { $_ -match ':' } | ForEach-Object { ($_ -split ':')[1].Trim() }
}
$base = [Convert]::ToUInt64((& $ctl base), 16)
$lines = (& $ctl "findnear $Radius" -TimeoutMs 60000) -split "`n"
$player = [Convert]::ToUInt64((($lines[0] -split 'player=')[1] -split ' ')[0], 16)
$pvt = [Convert]::ToUInt64((ReadQ $player 1), 16)
$pslots = @(ReadQ $pvt $Entries)
"base={0:x} player={1:x} player vt rva={2:x}" -f $base, $player, ($pvt - $base)
$byVt = @{}
foreach ($l in $lines | Select-Object -Skip 1) {
    $p = $l.Trim() -split ' '
    if ($p.Count -lt 5 -or $p[1] -notlike 'vt=*') { continue }
    $vtr = $p[1].Substring(3)
    if (-not $byVt.ContainsKey($vtr)) { $byVt[$vtr] = @{ obj = $p[0]; pos = ($p[2..4] -join ','); n = 0 } }
    $byVt[$vtr].n++
}
$rows = foreach ($k in $byVt.Keys) {
    $slots = @(ReadQ ($base + [Convert]::ToUInt64($k, 16)) $Entries)
    $same = 0; for ($i = 0; $i -lt [math]::Min($slots.Count, $pslots.Count); $i++) { if ($slots[$i] -eq $pslots[$i]) { $same++ } }
    [pscustomobject]@{ vt = $k; shared = $same; count = $byVt[$k].n; obj = $byVt[$k].obj; pos = $byVt[$k].pos }
}
$rows | Sort-Object shared -Descending | Select-Object -First 12 | Format-Table -AutoSize | Out-String -Width 200
