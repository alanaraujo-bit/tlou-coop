param([Parameter(Mandatory)][string[]]$Keys, [int]$HoldMs = 150, [int]$GapMs = 300)
# Holds keys inside the game through the mod's GetKeyboardState hook (no OS focus). Combo: "ctrl+tilde".
$vk = @{ ctrl=0x11; lctrl=0xA2; shift=0x10; alt=0x12; tilde=0xC0; enter=0x0D; esc=0x1B; up=0x26; down=0x28; left=0x25; right=0x27; space=0x20; tab=0x09; backspace=0x08; pgup=0x21; pgdn=0x22 }
$ctl = Join-Path $PSScriptRoot 'coopctl.ps1'
foreach ($k in $Keys) {
    $parts = $k -split ':'; $ms = if ($parts.Count -gt 1) { [int]$parts[1] } else { $HoldMs }
    $codes = $parts[0] -split '\+' | ForEach-Object { if ($vk.ContainsKey($_)) { $vk[$_] } else { [int][char]$_.ToUpper() } }
    $r = & $ctl ("key $ms " + (($codes | ForEach-Object { '{0:x}' -f $_ }) -join ' '))
    Start-Sleep -Milliseconds ($ms + $GapMs)
    "$k -> $r"
}
