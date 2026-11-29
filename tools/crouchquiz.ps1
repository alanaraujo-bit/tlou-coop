param([int]$HoldSec = 8, [string]$ShotDir = "", [double]$From = -9, [double]$To = -1.5, [double]$Side = 1.5)
# Runs each npc-move-to motion variant with a big on-screen label so a person can say which one crouches.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$ahead = Join-Path $PSScriptRoot 'ahead.ps1'
$tests = @(
    @{ n = 1; a = 's:none i:0 i:0 s:none' },
    @{ n = 2; a = 's:crouch i:0 i:0 s:none' },
    @{ n = 3; a = 's:none i:0 i:0 s:crouch' },
    @{ n = 4; a = 's:crouch-tense i:0 i:0 s:none' },
    @{ n = 5; a = 's:none i:0 i:0 s:crouch-tense' },
    @{ n = 6; a = 's:stealth-walk i:0 i:0 s:none' },
    @{ n = 7; a = 's:none i:0 i:0 s:stealth-walk' },
    @{ n = 8; a = 's:crouch-relaxed i:0 i:0 s:none' },
    @{ n = 9; a = 's:none i:0 i:0 s:crouch-relaxed' }
)
foreach ($t in $tests) {
    $e = [Convert]::ToUInt64(((& $ctl ellie) -split 'addr=')[1].Split(' ')[0], 16)
    $p0 = (& $ahead -Dist $From -Side $Side) -split ','
    & $ctl ("writef {0:x} {1} {2} {3}" -f ($e + 0x1b0), $p0[0], $p0[1], $p0[2]) | Out-Null
    & $ctl "label TESTE $($t.n)" | Out-Null
    Start-Sleep -Milliseconds 400
    $pt = & $ahead -Dist $To -Side $Side
    & $ctl "call npc-move-to s:ellie p:$pt i:0 i:0 $($t.a)" | Out-Null
    "TESTE $($t.n): $($t.a)"
    if ($ShotDir) {
        $sh = Join-Path $ShotDir "shot.ps1"
        foreach ($ms in 900, 1800, 2800) { Start-Sleep -Milliseconds ($ms - $(if ($ms -eq 900) { 0 } elseif ($ms -eq 1800) { 900 } else { 1800 })); & $sh -Scale 0.35 -Out (Join-Path $ShotDir ("q{0}_{1}.png" -f $t.n, $ms)) | Out-Null }
        Start-Sleep ([Math]::Max(1, $HoldSec - 3))
    } else { Start-Sleep $HoldSec }
}
& $ctl "label" | Out-Null

