param([double]$SX = 5, [double]$SZ = -11, [double]$EX = 3, [double]$EZ = -4, [string]$ShotDir, [string[]]$Variants)
# Self-checked visual test: Ellie walks between two world points (relative to the player) per variant.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$inv = [Globalization.CultureInfo]::InvariantCulture
$p = (& $ctl pos) -split ' '; $x = [double]$p[1]; $y = [double]$p[2]; $z = [double]$p[3]
if (-not $Variants) { $Variants = 's:none i:0 i:0 s:none', 's:crouch i:0 i:0 s:none', 's:none i:0 i:0 s:crouch', 's:crouch-tense i:0 i:0 s:none', 's:none i:0 i:0 s:crouch-tense', 's:stealth-walk i:0 i:0 s:none', 's:none i:0 i:0 s:stealth-walk', 's:crouch-relaxed i:0 i:0 s:none', 's:none i:0 i:0 s:crouch-relaxed' }
$n = 0
foreach ($v in $Variants) {
    $n++
    $e = [Convert]::ToUInt64(((& $ctl ellie) -split 'addr=')[1].Split(' ')[0], 16)
    & $ctl ([string]::Format($inv, "writef {0:x} {1} {2} {3}", ($e + 0x1b0), ($x + $SX), $y, ($z + $SZ))) | Out-Null
    & $ctl "label TESTE $n" | Out-Null
    Start-Sleep -Milliseconds 500
    & $ctl ([string]::Format($inv, "call npc-move-to s:ellie p:{0:F2},{1:F2},{2:F2} i:0 i:0 {3}", ($x + $EX), $y, ($z + $EZ), $v)) | Out-Null
    foreach ($ms in 1200, 2400) {
        Start-Sleep -Milliseconds 1200
        if ($ShotDir) { & (Join-Path $ShotDir 'shot.ps1') -Scale 0.3 -Out (Join-Path $ShotDir ("v{0}_{1}.png" -f $n, $ms)) | Out-Null }
    }
    "TESTE ${n}: $v"
    Start-Sleep 3
}
& $ctl label | Out-Null
