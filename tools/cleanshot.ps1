param([Parameter(Mandatory)][string]$Out, [int]$Width = 2400, [int]$CropTop = 56, [int]$Quality = 92)
# Full-resolution screenshot for docs: hides the engine debug overlay (devflags 3f2f 0), crops the top strip
# (external FPS overlays), resizes to $Width and saves JPEG (or PNG if $Out ends in .png).
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @"
using System.Runtime.InteropServices;
public static class DpiC { [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); }
"@
[DpiC]::SetProcessDPIAware() | Out-Null
$Out = [IO.Path]::GetFullPath((Join-Path (Get-Location) $Out))   # GDI+ needs an absolute path
& (Join-Path $PSScriptRoot 'coopctl.ps1') 'devflags 3f2f 0' | Out-Null
Start-Sleep -Milliseconds 250
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$full = New-Object System.Drawing.Bitmap $b.Width, ($b.Height - $CropTop)
$g = [System.Drawing.Graphics]::FromImage($full)
$g.CopyFromScreen(0, $CropTop, 0, 0, $full.Size)
$h = [int]($full.Height * $Width / $full.Width)
$small = New-Object System.Drawing.Bitmap $Width, $h
$g2 = [System.Drawing.Graphics]::FromImage($small)
$g2.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g2.DrawImage($full, 0, 0, $Width, $h)
if ($Out -like '*.png') { $small.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png) }
else {
    $codec = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object MimeType -eq 'image/jpeg'
    $ep = New-Object System.Drawing.Imaging.EncoderParameters 1
    $ep.Param[0] = [System.Drawing.Imaging.EncoderParameter]::new([System.Drawing.Imaging.Encoder]::Quality, [long]$Quality)
    $small.Save($Out, $codec, $ep)
}
$g.Dispose(); $g2.Dispose(); $full.Dispose(); $small.Dispose()
"saved $Out"


