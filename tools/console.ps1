param([int]$Skip = 0, [int]$Last = 40, [switch]$Count)
# Reads the game's redirected debug console (T1X.Coop.console.log) without locking it.
# Game folder: $env:TLOU_DIR, or the folder that contains this repo.
$game = if ($env:TLOU_DIR) { $env:TLOU_DIR } else { Split-Path (Split-Path $PSScriptRoot -Parent) -Parent }
$p = Join-Path $game 'T1X.Coop.console.log'
$fs = [IO.File]::Open($p, 'Open', 'Read', 'ReadWrite,Delete')
$sr = New-Object IO.StreamReader($fs)
$lines = $sr.ReadToEnd() -split "`r?`n"
$sr.Close()
if ($Count) { return $lines.Count }
$lines | Select-Object -Skip $Skip | Select-Object -Last $Last
