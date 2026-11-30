param([Parameter(Mandatory)][string[]]$Targets, [int]$MaxLines = 200)
# Decompiles functions with Ghidra headless. Target: "rva:<hex>" or an exact string the function references.
# Env: GHIDRA_DIR (Ghidra install), GHIDRA_PROJ (project folder holding project 'tlou' with tlou-i.exe), JAVA_HOME (JDK 25+).
$gh = if ($env:GHIDRA_DIR) { $env:GHIDRA_DIR } else { 'C:\Tools\ghidra_12.2_PUBLIC' }
$proj = if ($env:GHIDRA_PROJ) { $env:GHIDRA_PROJ } else { 'C:\Tools\ghidra-proj' }
# analyzeHeadless.bat breaks on spaces in -scriptPath (the game folder has them): use a copy in the project folder.
$scripts = Join-Path $proj 'scripts'
New-Item -ItemType Directory -Force $scripts | Out-Null
Copy-Item (Join-Path $PSScriptRoot 'ghidra\*.java') $scripts -Force
$q = Join-Path $proj 'q-decomp.txt'
Set-Content $q $Targets
New-Item -ItemType File -Force (Join-Path $proj 'empty.txt') | Out-Null
$env:GHIDRA_HEADLESS_MAXMEM = '12G'
if (-not $env:JAVA_HOME) { throw 'Set JAVA_HOME to a JDK 25+' }
$env:PATH = "$env:JAVA_HOME\bin;$env:PATH"
# stdin must be a real file: an inherited closed stdin kills the JVM when the decompiler starts.
$p = Start-Process -FilePath (Join-Path $gh 'support\analyzeHeadless.bat') -ArgumentList $proj, 'tlou', '-process', 'tlou-i.exe', '-noanalysis', '-readOnly', '-scriptPath', $scripts, '-postScript', 'DecompStr.java', "@$q" -RedirectStandardInput (Join-Path $proj 'empty.txt') -RedirectStandardOutput (Join-Path $proj 'decomp.log') -RedirectStandardError (Join-Path $proj 'decomp.err') -NoNewWindow -PassThru -Wait
$out = Get-Content (Join-Path $proj 'decomp.log') | ForEach-Object { $_ -replace '^INFO  DecompStr\.java> ', '' -replace ' \(GhidraScript\)\s*$', '' } | Where-Object { $_ -notmatch '^(INFO|WARN|    C:\\)' }
$out | Where-Object { $_ -notmatch '^\s+(undefined|longlong|int|char|uint|ulonglong|float)\S* \S+;$' } | Select-Object -First $MaxLines

