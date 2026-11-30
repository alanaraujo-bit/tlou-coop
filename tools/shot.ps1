param([string]$Out = "$env:TEMP\shot.jpg", [double]$X = 0, [double]$Y = 0, [double]$W = 1, [double]$H = 1, [int]$Width = 800, [int]$Quality = 60)
# Quick look at the game for automated tests: primary-screen capture of a normalized region
# (X,Y,W,H in 0..1), debug overlays hidden, scaled to $Width. Small files for fast checks.
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @"
using System.Runtime.InteropServices;
public static class DpiS { [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); }
"@
[DpiS]::SetProcessDPIAware() | Out-Null
& (Join-Path $PSScriptRoot 'coopctl.ps1') 'devflags 3f2f 0' | Out-Null
Start-Sleep -Milliseconds 150
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$rx = [int]($b.Width * $X); $ry = [int]($b.Height * $Y); $rw = [int]($b.Width * $W); $rh = [int]($b.Height * $H)
$full = New-Object System.Drawing.Bitmap $rw, $rh
$g = [System.Drawing.Graphics]::FromImage($full)
$g.CopyFromScreen($rx, $ry, 0, 0, $full.Size)
$h2 = [int]($rh * $Width / $rw)
$small = New-Object System.Drawing.Bitmap $Width, $h2
$g2 = [System.Drawing.Graphics]::FromImage($small)
$g2.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g2.DrawImage($full, 0, 0, $Width, $h2)
$codec = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object MimeType -eq 'image/jpeg'
$ep = New-Object System.Drawing.Imaging.EncoderParameters 1
$ep.Param[0] = [System.Drawing.Imaging.EncoderParameter]::new([System.Drawing.Imaging.Encoder]::Quality, [long]$Quality)
$small.Save([IO.Path]::GetFullPath($Out), $codec, $ep)
$g.Dispose(); $g2.Dispose(); $full.Dispose(); $small.Dispose()
& (Join-Path $PSScriptRoot 'coopctl.ps1') 'devflags 3f2f 1' | Out-Null   # the dev menu needs it
