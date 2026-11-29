param([string]$VtRva = '2cf7248', [int]$Rounds = 6)
# Finds the engine slot that tracks a relocating object: candidates = slots holding one instance's address,
# kept only if, after that instance moves in memory, they hold its new address.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
function Instances { @(((& $ctl "chars $VtRva" -TimeoutMs 30000) -split "`n" | Select-Object -Skip 1) | ForEach-Object { ($_.Trim() -split ' ')[0] }) }
$prev = Instances
$cands = @{}
foreach ($o in $prev) { $cands[$o] = @(((& $ctl "refs $o" -TimeoutMs 30000) -split "`n" | Select-Object -Skip 1) | ForEach-Object { $_.Trim() }) }
"instances: $($prev -join ' '); slots: " + (($prev | ForEach-Object { "$_=$($cands[$_].Count)" }) -join ' ')
for ($i = 0; $i -lt $Rounds; $i++) {
    & (Join-Path $PSScriptRoot 'pad.ps1') 'stick:0,32000,0,0:3000' | Out-Null
    Start-Sleep 2
    $now = Instances
    $gone = @($prev | Where-Object { $now -notcontains $_ }); $new = @($now | Where-Object { $prev -notcontains $_ })
    if ($gone.Count -eq 1 -and $new.Count -eq 1) {
        $keep = @($cands[$gone[0]] | Where-Object { (((& $ctl "readq $_ 1") -split ':')[1].Trim()) -eq $new[0] })
        "round ${i}: $($gone[0]) -> $($new[0]); slots still tracking: $($keep.Count) $($keep -join ' ')"
        $cands[$new[0]] = $keep; $cands.Remove($gone[0])
        if ($keep.Count -le 3) { break }
    } else { "round ${i}: no single relocation (gone=$($gone -join ',') new=$($new -join ','))" }
    $prev = $now
}
