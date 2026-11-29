param([string]$Move = 'stick:0,32000,0,0:2500', [double]$MinDelta = 0.3)
# Samples resolver objects (float3 at +0x1b0) before/after a pad action and prints those that moved.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
function Snap { $m = @{}; (& $ctl objs) -split "`n" | Select-Object -Skip 1 | ForEach-Object { $p = $_.Trim() -split ' '; if ($p[1] -eq 'ok') { $m[$p[0]] = [double[]]$p[2..4] } }; $m }
$a = Snap
& (Join-Path $PSScriptRoot 'pad.ps1') $Move | Out-Null
$b = Snap
"objects: before=$($a.Count) after=$($b.Count)"
foreach ($k in $b.Keys) {
    if (-not $a.ContainsKey($k)) { continue }
    $o = $a[$k]; $n = $b[$k]
    $d = [math]::Sqrt(($n[0]-$o[0])*($n[0]-$o[0]) + ($n[1]-$o[1])*($n[1]-$o[1]) + ($n[2]-$o[2])*($n[2]-$o[2]))
    if ($d -ge $MinDelta) { "{0}  ({1:N2},{2:N2},{3:N2}) -> ({4:N2},{5:N2},{6:N2})  d={7:N2}" -f $k, $o[0], $o[1], $o[2], $n[0], $n[1], $n[2], $d }
}
