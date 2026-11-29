# Builds dist\TLOU-Coop-v0.3.zip: loader, mod, ini template and the PT-BR readme.
$repo = Split-Path $PSScriptRoot -Parent
$out = Join-Path $repo 'dist\TLOU-Coop'
Remove-Item -Recurse -Force (Join-Path $repo 'dist') -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out | Out-Null
# Ultimate ASI Loader x64 (github.com/ThirteenAG/Ultimate-ASI-Loader, MIT): point UAL_DLL at its dinput8.dll.
if (-not $env:UAL_DLL -or -not (Test-Path $env:UAL_DLL)) { throw 'Set $env:UAL_DLL to the Ultimate ASI Loader x64 dinput8.dll' }
Copy-Item $env:UAL_DLL (Join-Path $out 'winmm.dll')
if (Test-Path (Join-Path $repo 'third_party')) { Copy-Item (Join-Path $repo 'third_party\*') $out -Recurse }
Copy-Item (Join-Path $repo 'out\bin\T1X.Coop\T1X.Coop.asi') $out
Copy-Item (Join-Path $repo 'dist-template\LEIA-ME.txt') $out
Copy-Item (Join-Path $repo 'dist-template\INSTALAR.ps1') $out
Set-Content (Join-Path $out 'T1X.Coop.ini') @"
[Settings]
bDebugMenu = true
bShowDebugConsole = false
fDebugMenuSize = 0.6
bExtendedDebugMenu = true

[Coop]
; IP do OUTRO jogador (rede local, Tailscale, ZeroTier ou Radmin VPN)
PeerIP = 0.0.0.0
Port = 47601
AutoStart = 1
; host = joga de Joel, companion = joga de Ellie
Role = host
"@
Compress-Archive -Path "$out\*" -DestinationPath (Join-Path $repo 'dist\TLOU-Coop-v0.3.zip') -Force
Get-ChildItem (Join-Path $repo 'dist') -Recurse | Select-Object FullName, Length




