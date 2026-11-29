param([double]$Radius = 8, [string]$Move = 'stick:0,32000,0,0:4000', [int]$SettleMs = 3000, [double]$MinMove = 2.5)
# Finds actor-heap objects that stay near the player while the player walks (companions, attached props).
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
function Near { $m = @{}; $lines = (& $ctl "findnear $Radius" -TimeoutMs 60000) -split "`n"; $lines[0] | Out-Host
    foreach ($l in $lines | Select-Object -Skip 1) { $p = $l.Trim() -split ' '; if ($p.Count -ge 5) { $m[$p[0]] = @{ vt = $p[1]; pos = [double[]]$p[2..4] } } }; $m }
$a = Near
& (Join-Path $PSScriptRoot 'pad.ps1') $Move | Out-Null
Start-Sleep -Milliseconds $SettleMs
$b = Near
$rows = foreach ($k in $b.Keys) {
    if (-not $a.ContainsKey($k)) { continue }
    $o = $a[$k].pos; $n = $b[$k].pos
    $d = [math]::Sqrt(($n[0]-$o[0])*($n[0]-$o[0]) + ($n[1]-$o[1])*($n[1]-$o[1]) + ($n[2]-$o[2])*($n[2]-$o[2]))
    if ($d -ge $MinMove) { [pscustomobject]@{ obj = $k; vt = $b[$k].vt; moved = [math]::Round($d, 2); now = ($n | ForEach-Object { [math]::Round($_, 2) }) -join ',' } }
}
$rows | Sort-Object vt | Format-Table -AutoSize | Out-String -Width 200
