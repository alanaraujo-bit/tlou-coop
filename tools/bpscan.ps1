param([Parameter(Mandatory)][string]$Base, [int]$From = 0, [int]$To = 0x400, [int]$Ms = 500, [string]$Pad = 'pad 0 0 20000 0 0 0 0 3000', [string]$Skip = '12c82|2026bd2', [switch]$Write)
# Research: sweeps read (or write) hardware breakpoints over [Base+From, Base+To) in 32-byte groups (4 x 8 bytes)
# while the virtual pad is held, and prints code that touched each group, minus stacks matching $Skip.
$c = Join-Path $PSScriptRoot 'coopctl.ps1'
$b = [Convert]::ToUInt64($Base, 16)
for ($o = $From; $o -lt $To; $o += 32) {
    & $c $Pad | Out-Null
    Start-Sleep -Milliseconds 200
    $a = $b + $o
    $cmd = 'hwbp {0:x} {1} {2}+{3:x} +{4:x} +{5:x}' -f $a, $Ms, $(if ($Write) { 'w ' } else { '' }), ($a + 8), ($a + 16), ($a + 24)
    $r = & $c $cmd -TimeoutMs ($Ms + 4000)
    $lines = $r -split "`n" | Select-Object -Skip 1 | Where-Object { $_ -and $_ -notmatch $Skip }
    if ($lines) { '+{0:x}:' -f $o; $lines }
}
