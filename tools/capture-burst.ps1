param([Parameter(Mandatory)][string]$OutDir, [int]$Frames = 40, [int]$IntervalMs = 100, [int]$X = 0, [int]$Y = 0, [int]$W = 3440, [int]$H = 1440, [double]$Scale = 0.35)
# Captures a burst of screen frames (for README GIFs). Frames are named f0000.png ...
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System.Runtime.InteropServices;
public static class DpiB { [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); }
"@
[DpiB]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$bmp = New-Object System.Drawing.Bitmap $W, $H
$g = [System.Drawing.Graphics]::FromImage($bmp)
$sw = [Diagnostics.Stopwatch]::StartNew()
for ($i = 0; $i -lt $Frames; $i++) {
    $g.CopyFromScreen($X, $Y, 0, 0, (New-Object System.Drawing.Size $W, $H))
    $small = New-Object System.Drawing.Bitmap $bmp, ([int]($W * $Scale)), ([int]($H * $Scale))
    $small.Save((Join-Path $OutDir ('f{0:D4}.png' -f $i)), [System.Drawing.Imaging.ImageFormat]::Png)
    $small.Dispose()
    $wait = ($i + 1) * $IntervalMs - $sw.ElapsedMilliseconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds $wait }
}
$g.Dispose(); $bmp.Dispose()
"{0} frames in {1:F1}s" -f $Frames, $sw.Elapsed.TotalSeconds
