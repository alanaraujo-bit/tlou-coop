param([Parameter(Mandatory)][string[]]$Targets, [int]$MaxLines = 200)
# Decompiles functions with Ghidra headless. Target: "rva:<hex>" or an exact string the function references.
$q = 'C:\Tools\ghidra-proj\q-decomp.txt'
Set-Content $q $Targets
New-Item -ItemType File -Force C:\Tools\ghidra-proj\empty.txt | Out-Null
$env:GHIDRA_HEADLESS_MAXMEM = '12G'
$env:JAVA_HOME = 'C:\Program Files\Microsoft\jdk-25.0.5.103-hotspot'
$env:PATH = "$env:JAVA_HOME\bin;$env:PATH"
# stdin must be a real file: an inherited closed stdin kills the JVM when the decompiler starts.
$p = Start-Process -FilePath 'C:\Tools\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat' -ArgumentList 'C:\Tools\ghidra-proj', 'tlou', '-process', 'tlou-i.exe', '-noanalysis', '-readOnly', '-scriptPath', 'C:\Tools\ghidra-proj', '-postScript', 'DecompStr.java', "@$q" -RedirectStandardInput C:\Tools\ghidra-proj\empty.txt -RedirectStandardOutput C:\Tools\ghidra-proj\decomp.log -RedirectStandardError C:\Tools\ghidra-proj\decomp.err -NoNewWindow -PassThru -Wait
$out = Get-Content C:\Tools\ghidra-proj\decomp.log | ForEach-Object { $_ -replace '^INFO  DecompStr\.java> ', '' -replace ' \(GhidraScript\)\s*$', '' } | Where-Object { $_ -notmatch '^(INFO|WARN|    C:\\)' }
$out | Where-Object { $_ -notmatch '^\s+(undefined|longlong|int|char|uint|ulonglong|float)\S* \S+;$' } | Select-Object -First $MaxLines
