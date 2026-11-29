param([Parameter(Mandatory)][string[]]$Steps, [int]$GapMs = 350)
# Plays gamepad steps through the mod. Step: "<buttons>[:ms]" or "stick:<lx>,<ly>,<rx>,<ry>:ms".
# Buttons: a b x y up down left right start back lb rb ls rs lt rt, joined with '+'.
$bits = @{ up=0x1; down=0x2; left=0x4; right=0x8; start=0x10; back=0x20; ls=0x40; rs=0x80; lb=0x100; rb=0x200; a=0x1000; b=0x2000; x=0x4000; y=0x8000 }
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
foreach ($s in $Steps) {
    $parts = $s -split ':'
    $ms = 120; $btn = 0; $lx = 0; $ly = 0; $rx = 0; $ry = 0; $lt = 0; $rt = 0
    if ($parts[0] -eq 'stick') {
        $v = $parts[1] -split ','; $lx, $ly, $rx, $ry = [int]$v[0], [int]$v[1], [int]$v[2], [int]$v[3]
        if ($parts.Count -gt 2) { $ms = [int]$parts[2] }
    } else {
        foreach ($b in ($parts[0] -split '\+')) {
            if ($b -eq 'lt') { $lt = 255 } elseif ($b -eq 'rt') { $rt = 255 } elseif ($b -eq 'none') { } else { $btn = $btn -bor $bits[$b] }
        }
        if ($parts.Count -gt 1) { $ms = [int]$parts[1] }
    }
    $r = & $ctl ("pad {0:x} {1} {2} {3} {4} {5} {6} {7}" -f $btn, $lx, $ly, $rx, $ry, $lt, $rt, $ms)
    Start-Sleep -Milliseconds ($ms + $GapMs)
    "$s -> $r"
}
