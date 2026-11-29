# Brings the game to the foreground and tells it it has activation and keyboard focus.
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class Fw {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte sc, uint f, UIntPtr e);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
}
"@
$p = Get-Process tlou-i -ErrorAction Stop | Select-Object -First 1
$h = $p.MainWindowHandle
[Fw]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero)      # Alt down unlocks SetForegroundWindow
[Fw]::SetForegroundWindow($h) | Out-Null
[Fw]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
[Fw]::PostMessage($h, 0x1C, [IntPtr]1, [IntPtr]0) | Out-Null   # WM_ACTIVATEAPP
[Fw]::PostMessage($h, 0x06, [IntPtr]1, [IntPtr]0) | Out-Null   # WM_ACTIVATE (WA_ACTIVE)
[Fw]::PostMessage($h, 0x07, [IntPtr]0, [IntPtr]0) | Out-Null   # WM_SETFOCUS
Start-Sleep -Milliseconds 300
"foreground: " + ([Fw]::GetForegroundWindow() -eq $h)
