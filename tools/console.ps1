param([int]$Skip = 0, [int]$Last = 40, [switch]$Count)
# Reads the game's redirected debug console (T1X.Coop.console.log) without locking it.
$p = 'C:\Games\The Last of Us - Part I\T1X.Coop.console.log'
$fs = [IO.File]::Open($p, 'Open', 'Read', 'ReadWrite,Delete')
$sr = New-Object IO.StreamReader($fs)
$lines = $sr.ReadToEnd() -split "`r?`n"
$sr.Close()
if ($Count) { return $lines.Count }
$lines | Select-Object -Skip $Skip | Select-Object -Last $Last
