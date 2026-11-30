# Instalador do TLOU Co-op: copia os arquivos para a pasta do jogo e configura o T1X.Coop.ini.
# Uso: botão direito > "Executar com o PowerShell" (ou: powershell -ExecutionPolicy Bypass -File INSTALAR.ps1)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Find-GameFolder {
    $candidates = @(
        "$env:ProgramFiles(x86)\Steam\steamapps\common\The Last of Us Part I",
        "$env:ProgramFiles\Steam\steamapps\common\The Last of Us Part I",
        "C:\Games\The Last of Us - Part I"
    )
    foreach ($c in $candidates) { if (Test-Path (Join-Path $c 'tlou-i.exe')) { return $c } }
    return $null
}

Write-Host "=== TLOU Co-op - instalador ===" -ForegroundColor Cyan
$game = Find-GameFolder
if ($game) { Write-Host "Pasta do jogo encontrada: $game" }
$typed = Read-Host "Pasta do jogo (Enter para usar a acima)"
if ($typed) { $game = $typed.Trim('"') }
if (-not $game -or -not (Test-Path (Join-Path $game 'tlou-i.exe'))) { throw "tlou-i.exe nao encontrado em '$game'." }

$role = ''
while ($role -ne 'host' -and $role -ne 'companion') {
    $r = Read-Host "Voce joga de JOEL (1) ou de ELLIE (2)?"
    if ($r -eq '1') { $role = 'host' } elseif ($r -eq '2') { $role = 'companion' }
}
$ip = ''
while ($ip -notmatch '^(\d{1,3}\.){3}\d{1,3}$') { $ip = (Read-Host "IP do OUTRO jogador (rede local, Tailscale, ZeroTier ou Radmin)").Trim() }
$port = Read-Host "Porta UDP (Enter = 47601, tem que ser igual nos dois)"
if (-not $port) { $port = '47601' }
if ($port -notmatch '^\d+$' -or [int]$port -lt 1024 -or [int]$port -gt 65535) { throw "Porta invalida." }

if (Get-Process tlou-i -ErrorAction SilentlyContinue) { throw "Feche o jogo antes de instalar." }
foreach ($f in 'winmm.dll', 'T1X.Coop.asi') { Copy-Item (Join-Path $here $f) $game -Force }
$ini = Join-Path $game 'T1X.Coop.ini'
if (Test-Path $ini) { Copy-Item $ini "$ini.bak" -Force }
@"
[Settings]
bDebugMenu = true
bShowDebugConsole = false
fDebugMenuSize = 0.6
bExtendedDebugMenu = true

[Coop]
PeerIP = $ip
Port = $port
AutoStart = 1
Role = $role
PuppetMode = 1
EnemySync = 1
SharedDeath = 1
FollowHost = 1
"@ | Set-Content -Path $ini -Encoding ASCII

Write-Host ""
Write-Host "Instalado em: $game" -ForegroundColor Green
Write-Host "Papel: $(if ($role -eq 'host') { 'Joel (host)' } else { 'Ellie (companion)' }) | parceiro: ${ip}:$port"
Write-Host "Se o Firewall do Windows perguntar ao abrir o jogo, permita em redes privadas."
Write-Host "Leia LEIA-ME.txt para como escolher o mesmo capitulo."
Read-Host "Enter para sair"
