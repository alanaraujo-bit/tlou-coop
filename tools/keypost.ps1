param([Parameter(Mandatory)][string[]]$Keys, [int]$HoldMs = 120, [int]$GapMs = 300)
# Posts WM_KEYDOWN/WM_KEYUP straight to the game window (no OS focus needed). Combo: "ctrl+tilde".
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class Kp {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint c, uint t);
}
"@
$vk = @{ ctrl=0x11; shift=0x10; alt=0x12; tilde=0xC0; enter=0x0D; esc=0x1B; up=0x26; down=0x28; left=0x25; right=0x27; space=0x20; tab=0x09; backspace=0x08; pgup=0x21; pgdn=0x22 }
$h = (Get-Process tlou-i -ErrorAction Stop | Select-Object -First 1).MainWindowHandle
function Lp([int]$v, [bool]$up) {
    $sc = [Kp]::MapVirtualKey($v, 0)
    $l = 1 -bor ($sc -shl 16)
    if ($up) { $l = $l -bor 0xC0000000 }
    [IntPtr][int64]$l
}
foreach ($k in $Keys) {
    $combo = $k -split '\+' | ForEach-Object { if ($vk.ContainsKey($_)) { $vk[$_] } else { [int][char]$_.ToUpper() } }
    foreach ($v in $combo) { [Kp]::PostMessage($h, 0x100, [IntPtr]$v, (Lp $v $false)) | Out-Null }
    Start-Sleep -Milliseconds $HoldMs
    [array]::Reverse($combo)
    foreach ($v in $combo) { [Kp]::PostMessage($h, 0x101, [IntPtr]$v, (Lp $v $true)) | Out-Null }
    Start-Sleep -Milliseconds $GapMs
}
"posted: $($Keys -join ' ')"
