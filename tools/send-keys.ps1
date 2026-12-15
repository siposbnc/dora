<#
.SYNOPSIS
  Brings the Dora window to the front and sends keystrokes to it (SendKeys syntax:
  ^ = Ctrl, + = Shift, % = Alt, {ENTER}, {BACKSPACE}, {TAB}...). For scripted UI checks.
.EXAMPLE
  ./tools/send-keys.ps1 '^t'                 # Ctrl+T
  ./tools/send-keys.ps1 '^l', 'D:\Dev{ENTER}' # several steps, with a pause between them
#>
param([Parameter(Mandatory)] [string[]] $Keys, [int] $PauseMs = 600, [string] $ProcessName = 'Dora.App')
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Fg {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
}
'@
$p = Get-Process -Name $ProcessName | Where-Object MainWindowHandle -ne 0 | Select-Object -First 1
if (-not $p) { throw "No window for $ProcessName" }
# An Alt tap lets a background process take the foreground (Windows' foreground lock).
[Fg]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [Fg]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
[Fg]::ShowWindow($p.MainWindowHandle, 9) | Out-Null
[Fg]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
Start-Sleep -Milliseconds 300
foreach ($k in $Keys) {
    [System.Windows.Forms.SendKeys]::SendWait($k)
    Start-Sleep -Milliseconds $PauseMs
}
