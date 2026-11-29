param([int]$Speed = 0, [string]$Mode = 'none', [double]$Dist = 12, [int]$Ms = 2000)
# Sends Ellie (npc-move-to) to a point $Dist m ahead of the player and reports how far she got in $Ms.
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
$p = [Convert]::ToUInt64(((& $ctl pos) -split 'ptr=0x')[1], 16)
# Build a BoundFrame in the player's own frame, shifted forward: copy +0x180..+0x1d0 then edit position.
$pt = (& (Join-Path $PSScriptRoot 'ahead.ps1') -Dist $Dist) -split ','
$tmp = $p + 0x180   # reuse player's frame memory layout; we write our own copy into a scratch locator
$e0 = (((& $ctl ellie) -split 'pos=')[1] -split ' ')[0..2] | ForEach-Object { [double]$_ }
& $ctl ("call npc-move-to s:ellie p:{0} i:{1} i:0 s:{2} i:0 i:0 i:0" -f ($pt -join ','), $Speed, $Mode) | Out-Host
Start-Sleep -Milliseconds $Ms
$e1 = (((& $ctl ellie) -split 'pos=')[1] -split ' ')[0..2] | ForEach-Object { [double]$_ }
$d = [math]::Sqrt(($e1[0]-$e0[0])*($e1[0]-$e0[0]) + ($e1[2]-$e0[2])*($e1[2]-$e0[2]))
"speed=$Speed mode=$Mode moved {0:F2} m in {1} ms ({2:F2} m/s)" -f $d, $Ms, ($d * 1000 / $Ms)
